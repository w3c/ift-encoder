#include "ift/freq/bigram_shared_base_evaluator.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/inlined_vector.h"
#include "absl/functional/function_ref.h"
#include "absl/types/span.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/bigram_probability_calculator.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/segment_probability_cache.h"
#include "ift/freq/unicode_frequencies.h"

using absl::btree_set;
using absl::flat_hash_map;
using absl::InlinedVector;
using absl::Span;
using ift::common::CodepointSet;
using ift::common::SegmentSet;
using ift::encoder::Segment;
using ift::encoder::segment_index_t;
using ift::encoder::SubsetDefinition;

namespace ift::freq {

namespace {

struct CodepointItem {
  uint32_t raw_id;
  uint32_t flat_idx;
  uint32_t seg_idx;
  double unigram_prob;
};

template <typename ValidVec, typename InvalidVec>
void AppendEntryCodepoints(
    const BigramSharedBaseEvaluator::BigramSegmentCacheEntry& entry,
    uint32_t offset, uint32_t seg_idx, ValidVec& valid, InvalidVec& invalid) {
  for (size_t i = 0; i < entry.cp_ids.size(); ++i) {
    uint32_t flat_idx = offset + static_cast<uint32_t>(i);
    if (entry.cp_ids[i] == UnicodeFrequencies::CodepointId::kInvalid) {
      invalid.push_back({0, flat_idx, seg_idx, entry.unigram_probs[i]});
    } else {
      valid.push_back({static_cast<uint32_t>(entry.cp_ids[i]), flat_idx,
                       seg_idx, entry.unigram_probs[i]});
    }
  }
}

constexpr size_t kMaxCachedClauseStates = 16;
constexpr size_t kMaxCachedCrossSummaries = 4;
constexpr size_t kMaxRecentMergedQueries = 4;
constexpr size_t kMinSegmentsForClauseStateCache = 8;
constexpr size_t kMinSharedBaseSegments = 4;
constexpr size_t kMaxCrossTableExtraSegments = 128;
constexpr size_t kMaxCrossTableExtraCodepoints = 8192;

struct ExtraSegInfo {
  uint32_t seg_ordinal = 0;
  uint32_t u_count = 0;
  double unigram_total = 0.0;
  double bigram_total = 0.0;
  double max_single_bound = 0.0;
  double max_pair_bound = 0.0;
  double min_unigram_prob = 0.0;
  bool saturated = false;
  bool has_feature_tags = false;
};

bool CompareByRawId(const CodepointItem& a, const CodepointItem& b) {
  return a.raw_id < b.raw_id;
}

// Visits pairs between `lhs` and `rhs` where at least one side has an unknown
// (kInvalid) codepoint, using the independence fallback P(a, b) = P(a)*P(b).
template <typename PairFn>
bool ForEachFallbackPair(bool has_data, Span<const CodepointItem> lhs,
                         Span<const CodepointItem> rhs, bool skip_same_seg,
                         bool upper_triangle, PairFn&& on_pair) {
  for (size_t i = 0; i < lhs.size(); ++i) {
    const CodepointItem& a = lhs[i];
    size_t j_start = upper_triangle ? (i + 1) : 0;
    for (size_t j = j_start; j < rhs.size(); ++j) {
      const CodepointItem& b = rhs[j];
      if (skip_same_seg && a.seg_idx == b.seg_idx) continue;
      double p_ij = has_data ? (a.unigram_prob * b.unigram_prob) : 0.0;
      if (!on_pair(a, b, p_ij)) {
        return false;
      }
    }
  }
  return true;
}

// Visits all cross-segment pairs within one set (`valid` sorted ascending by
// raw_id, plus `invalid`). Stops early returning false if `on_pair` returns
// false.
template <typename PairFn>
bool ForEachIntraSetPair(const UnicodeFrequencies& freqs,
                         Span<const CodepointItem> valid,
                         Span<const CodepointItem> invalid, PairFn&& on_pair) {
  for (size_t i = 0; i + 1 < valid.size(); ++i) {
    const CodepointItem& item_i = valid[i];
    uint32_t seg_i = item_i.seg_idx;
    Span<const CodepointItem> remaining = valid.subspan(i + 1);
    bool ok = freqs.ForEachSortedRowPair(
        item_i.raw_id, item_i.unigram_prob, remaining,
        [seg_i, remaining](size_t k) { return remaining[k].seg_idx == seg_i; },
        [&](size_t k, double p_ij) {
          return on_pair(item_i, remaining[k], p_ij);
        });
    if (!ok) return false;
  }
  if (invalid.empty()) return true;
  bool has_data = freqs.HasData();
  return ForEachFallbackPair(has_data, invalid, valid, /*skip_same_seg=*/true,
                             /*upper_triangle=*/false, on_pair) &&
         ForEachFallbackPair(has_data, invalid, invalid, /*skip_same_seg=*/true,
                             /*upper_triangle=*/true, on_pair);
}

double DawsonSankoffBound(double unigram_total, double bigram_total) {
  if (unigram_total <= 0.0) {
    return 0.0;
  }
  // Guard against tiny negative floating-point drift when subtracting a
  // partial_total in leave-one-out subsets (which would make floor(2c/B) = -1
  // and k = 0).
  double c = std::max(0.0, bigram_total);
  double k = std::floor(2.0 * c / unigram_total) + 1.0;
  if (!std::isfinite(k)) {
    return 0.0;
  }
  return 2.0 * (unigram_total - c / k) / (k + 1.0);
}

template <typename PairFn>
bool ForEachDirectedSortedPair(const UnicodeFrequencies& freqs,
                               Span<const CodepointItem> src,
                               Span<const CodepointItem> dst,
                               PairFn&& on_pair) {
  if (src.empty() || dst.empty()) return true;
  size_t dst_start = 0;
  uint32_t max_dst_id = dst.back().raw_id;
  for (const CodepointItem& item_s : src) {
    if (item_s.raw_id >= max_dst_id) break;
    while (dst_start < dst.size() && dst[dst_start].raw_id <= item_s.raw_id) {
      ++dst_start;
    }
    if (dst_start == dst.size()) break;
    Span<const CodepointItem> targets = dst.subspan(dst_start);
    bool ok = freqs.ForEachSortedRowPair(
        item_s.raw_id, item_s.unigram_prob, targets,
        [](size_t) { return false; },
        [&](size_t k, double p_ij) {
          return on_pair(item_s, targets[k], p_ij);
        });
    if (!ok) return false;
  }
  return true;
}

// Visits all cross-pairs between two codepoint-disjoint sets A and B (both
// sorted ascending by raw_id), always passing set A first and set B second.
template <typename PairFn>
bool ForEachDisjointSetPair(const UnicodeFrequencies& freqs,
                            Span<const CodepointItem> valid_a,
                            Span<const CodepointItem> invalid_a,
                            Span<const CodepointItem> valid_b,
                            Span<const CodepointItem> invalid_b,
                            PairFn&& on_pair) {
  if (!ForEachDirectedSortedPair(freqs, valid_a, valid_b, on_pair)) {
    return false;
  }
  if (!ForEachDirectedSortedPair(
          freqs, valid_b, valid_a,
          [&](const CodepointItem& b, const CodepointItem& a, double p_ij) {
            return on_pair(a, b, p_ij);
          })) {
    return false;
  }
  if (invalid_a.empty() && invalid_b.empty()) return true;
  bool has_data = freqs.HasData();
  return ForEachFallbackPair(has_data, invalid_a, valid_b,
                             /*skip_same_seg=*/false, /*upper_triangle=*/false,
                             on_pair) &&
         ForEachFallbackPair(has_data, invalid_a, invalid_b,
                             /*skip_same_seg=*/false, /*upper_triangle=*/false,
                             on_pair) &&
         ForEachFallbackPair(has_data, valid_a, invalid_b,
                             /*skip_same_seg=*/false, /*upper_triangle=*/false,
                             on_pair);
}

ProbabilityBound KouniasBound(double unigram_total,
                              double max_partial_bigram_total,
                              double max_single_bound, double max_pair_bound,
                              double dawson_sankoff_bound) {
  // The bounds calculations are based on Kounias (1968):
  // https://projecteuclid.org/journals/annals-of-mathematical-statistics/volume-39/issue-6/Bounds-for-the-Probability-of-a-Union-with-Applications/10.1214/aoms/1177698049.full
  double lower = std::clamp(
      std::max({dawson_sankoff_bound, max_pair_bound, max_single_bound}), 0.0,
      1.0);
  double upper =
      std::max(std::min(unigram_total - max_partial_bigram_total, 1.0), lower);
  return ProbabilityBound(lower, upper);
}

template <typename T>
const T* StoreInRingBuffer(std::vector<std::unique_ptr<T>>& ring,
                           size_t max_size, size_t& next_evict,
                           std::unique_ptr<T> item,
                           const T* protected_entry = nullptr) {
  if (ring.size() < max_size) {
    ring.push_back(std::move(item));
    return ring.back().get();
  }
  if (protected_entry != nullptr && ring[next_evict].get() == protected_entry) {
    next_evict = (next_evict + 1) % max_size;
  }
  ring[next_evict] = std::move(item);
  const T* stored = ring[next_evict].get();
  next_evict = (next_evict + 1) % max_size;
  return stored;
}

}  // namespace

ProbabilityBound BigramSharedBaseEvaluator::FinalizeKouniasBound(
    double unigram_total, double bigram_total, double max_single_bound,
    double max_pair_bound, Span<const double> unigram_probs,
    Span<const double> partial_totals, double* out_max_partial) {
  size_t n = partial_totals.size();
  if (n == 0) {
    if (out_max_partial != nullptr) *out_max_partial = 0.0;
    return ProbabilityBound(0.0, 0.0);
  }
  if (n == 1) {
    if (out_max_partial != nullptr) *out_max_partial = partial_totals[0];
    return ProbabilityBound(max_single_bound, max_single_bound);
  }
  double max_partial_bigram_total = 0.0;
  double dawson_sankoff_bound = DawsonSankoffBound(unigram_total, bigram_total);
  if (n >= 4) {
    for (size_t i = 0; i < n; ++i) {
      double partial_total = partial_totals[i];
      max_partial_bigram_total =
          std::max(partial_total, max_partial_bigram_total);
      dawson_sankoff_bound =
          std::max(dawson_sankoff_bound,
                   DawsonSankoffBound(unigram_total - unigram_probs[i],
                                      bigram_total - partial_total));
    }
  } else {
    for (double partial_total : partial_totals) {
      max_partial_bigram_total =
          std::max(partial_total, max_partial_bigram_total);
    }
  }
  if (out_max_partial != nullptr) {
    *out_max_partial = max_partial_bigram_total;
  }
  return KouniasBound(unigram_total, max_partial_bigram_total, max_single_bound,
                      max_pair_bound, dawson_sankoff_bound);
}

struct BigramSharedBaseEvaluator::MergedClauseState {
  SegmentSet segments;
  CodepointSet codepoints;
  std::vector<CodepointItem> valid_items;
  std::vector<CodepointItem> invalid_items;
  std::vector<double> unigram_probs;
  std::vector<double> partial_totals;
  double unigram_total = 0.0;
  double bigram_total = 0.0;
  double max_single_bound = 0.0;
  double max_pair_bound = 0.0;
  double max_partial_total = 0.0;
  double min_unigram_prob = 0.0;
  bool saturated = false;
  bool has_feature_tags = false;
  ProbabilityBound codepoints_bound;
};

// Per-segment B x U summaries (size num_u_segs).
struct BigramSharedBaseEvaluator::BaseToExtraSummary {
  std::vector<double> bigram_sum;
  std::vector<double> max_pair;
  // max_{u in s} sum_{b in B} P(u, b).
  std::vector<double> max_partial;
  // max_{u in s} (sum_{b in B} P(u, b) - P(u)).
  std::vector<double> max_deficit;

  void FinalizePerSegment(size_t num_u_segs, Span<const CodepointItem> u_valid,
                          Span<const CodepointItem> u_invalid,
                          Span<const double> u_base_partial_sum) {
    max_partial.assign(num_u_segs, 0.0);
    max_deficit.assign(num_u_segs, -1.0);
    auto update = [&](const CodepointItem& item) {
      double base_p = u_base_partial_sum[item.flat_idx];
      max_partial[item.seg_idx] = std::max(max_partial[item.seg_idx], base_p);
      max_deficit[item.seg_idx] =
          std::max(max_deficit[item.seg_idx], base_p - item.unigram_prob);
    };
    for (const CodepointItem& item : u_valid) update(item);
    for (const CodepointItem& item : u_invalid) update(item);
  }
};

// Precomputed segment-level cross-bigram summaries for a shared base B and
// extra-segment union U, enabling O(|extra_segs|^2) evaluation of clauses
// (B U extra) when frequencies satisfy P(u, v) <= min(P(u), P(v)).
struct BigramSharedBaseEvaluator::SharedBaseCrossSummary {
  SegmentSet base_segments;
  SegmentSet union_extra;
  CodepointSet union_extra_cps;
  flat_hash_map<segment_index_t, ExtraSegInfo> extra_seg_map;
  size_t num_u_segs = 0;
  size_t total_u_cps = 0;
  std::vector<CodepointItem> u_valid;
  std::vector<CodepointItem> u_invalid;
  // Segment-level U x U tables (size num_u_segs * num_u_segs).
  std::vector<double> seg_pair_bigram_sum;
  std::vector<double> seg_pair_max_pair_bound;
  // Per-codepoint sum_{b in B} P(u, b), retained so diff_base extensions can
  // incrementally update `base_summary`.
  std::vector<double> u_base_partial_sum;
  BaseToExtraSummary base_summary;
};

BigramSharedBaseEvaluator::BigramSharedBaseEvaluator(
    const BigramProbabilityCalculator& calculator,
    SegmentProbabilityCache<BigramSegmentCacheEntry>& segment_cache)
    : calculator_(calculator), segment_cache_(segment_cache) {}

BigramSharedBaseEvaluator::~BigramSharedBaseEvaluator() = default;

ProbabilityBound BigramSharedBaseEvaluator::ComputeDisjointMergedBound(
    const UnicodeFrequencies& frequencies,
    Span<const BigramSegmentCacheEntry* const> entries, size_t total_codepoints,
    double unigram_total, double bigram_total, double max_single_bound,
    double max_pair_bound) {
  InlinedVector<double, 256> unigram_probs;
  InlinedVector<double, 256> partial_totals;
  InlinedVector<CodepointItem, 128> valid_items;
  InlinedVector<CodepointItem, 8> invalid_items;
  unigram_probs.reserve(total_codepoints);
  partial_totals.reserve(total_codepoints);
  valid_items.reserve(total_codepoints);

  for (size_t seg_idx = 0; seg_idx < entries.size(); ++seg_idx) {
    const BigramSegmentCacheEntry& entry = *entries[seg_idx];
    uint32_t offset = static_cast<uint32_t>(partial_totals.size());
    unigram_probs.insert(unigram_probs.end(), entry.unigram_probs.begin(),
                         entry.unigram_probs.end());
    partial_totals.insert(partial_totals.end(), entry.partial_totals.begin(),
                          entry.partial_totals.end());
    AppendEntryCodepoints(entry, offset, static_cast<uint32_t>(seg_idx),
                          valid_items, invalid_items);
  }
  std::sort(valid_items.begin(), valid_items.end(), CompareByRawId);
  bool ok = ForEachIntraSetPair(
      frequencies, valid_items, invalid_items,
      [&](const CodepointItem& a, const CodepointItem& b, double p_ij) {
        bigram_total += p_ij;
        partial_totals[a.flat_idx] += p_ij;
        partial_totals[b.flat_idx] += p_ij;
        max_pair_bound =
            std::max(a.unigram_prob + b.unigram_prob - p_ij, max_pair_bound);
        return max_pair_bound < 1.0;
      });
  if (!ok) {
    return ProbabilityBound(1.0, 1.0);
  }
  return FinalizeKouniasBound(unigram_total, bigram_total, max_single_bound,
                              max_pair_bound, unigram_probs, partial_totals);
}

const BigramSharedBaseEvaluator::BigramSegmentCacheEntry&
BigramSharedBaseEvaluator::GetOrComputeSegmentEntry(
    segment_index_t segment_index) const {
  return segment_cache_.GetOrCompute(
      segment_index, [this](const Segment& segment) {
        return calculator_.ComputeSegmentEntry(segment.Definition());
      });
}

void BigramSharedBaseEvaluator::SyncEpoch() const {
  uint64_t epoch = segment_cache_.Segments().CurrentEpoch();
  if (cached_states_epoch_ != epoch) {
    cached_clause_states_.clear();
    cached_cross_summaries_.clear();
    last_shared_base_query_.clear();
    recent_merged_queries_.clear();
    next_recent_merged_idx_ = 0;
    next_evict_idx_ = 0;
    next_cross_evict_idx_ = 0;
    cached_states_epoch_ = epoch;
  }
}

ProbabilityBound BigramSharedBaseEvaluator::StateBoundWithFeatureTags(
    const MergedClauseState& state, const SegmentSet& segment_indices) const {
  if (state.saturated) {
    return ProbabilityBound(1.0, 1.0);
  }
  return state.has_feature_tags
             ? calculator_.ApplyFeatureTags(CollectFeatureTags(segment_indices),
                                            state.codepoints_bound)
             : state.codepoints_bound;
}

bool BigramSharedBaseEvaluator::ClauseCanBeSkipped(const SegmentSet& clause,
                                                   double min_of_maxes) const {
  for (segment_index_t s : clause) {
    if (GetOrComputeSegmentEntry(s).monotone_min_bound >= min_of_maxes) {
      return true;
    }
  }
  return false;
}

btree_set<hb_tag_t> BigramSharedBaseEvaluator::CollectFeatureTags(
    const SegmentSet& segment_indices) const {
  btree_set<hb_tag_t> feature_tags;
  for (segment_index_t s : segment_indices) {
    const auto& seg_tags =
        segment_cache_.Segments().at(s).Definition().feature_tags;
    feature_tags.insert(seg_tags.begin(), seg_tags.end());
  }
  return feature_tags;
}

std::pair<const BigramSharedBaseEvaluator::MergedClauseState*, bool>
BigramSharedBaseEvaluator::FindExactOrBestBaseState(
    const SegmentSet& segment_indices) const {
  SyncEpoch();
  const MergedClauseState* best_base = nullptr;
  size_t best_size = 0;
  size_t query_size = segment_indices.size();
  for (const auto& state : cached_clause_states_) {
    size_t state_size = state->segments.size();
    if (state_size == query_size && state->segments == segment_indices) {
      return {state.get(), true};
    }
    if (state_size < query_size && state_size > best_size &&
        state_size * 2 >= query_size &&
        state->segments.is_subset_of(segment_indices)) {
      best_base = state.get();
      best_size = state_size;
    }
  }
  return {best_base, false};
}

std::unique_ptr<BigramSharedBaseEvaluator::MergedClauseState>
BigramSharedBaseEvaluator::BuildClauseState(
    const MergedClauseState* base, const SegmentSet& full_segments,
    const SegmentSet& extra_segments) const {
  auto make_saturated = [&]() {
    auto state = std::make_unique<MergedClauseState>();
    state->segments = full_segments;
    state->saturated = true;
    state->codepoints_bound = ProbabilityBound(1.0, 1.0);
    return state;
  };
  if (base != nullptr && base->saturated) {
    return make_saturated();
  }

  segment_cache_.SyncSize();
  CodepointSet all_codepoints = base ? base->codepoints : CodepointSet();
  double unigram_total = base ? base->unigram_total : 0.0;
  double bigram_total = base ? base->bigram_total : 0.0;
  double max_single_bound = base ? base->max_single_bound : 0.0;
  double max_pair_bound = base ? base->max_pair_bound : 0.0;
  bool has_feature_tags = base ? base->has_feature_tags : false;
  size_t extra_cp_count = 0;

  InlinedVector<const BigramSegmentCacheEntry*, 16> extra_entries;
  extra_entries.reserve(extra_segments.size());
  for (segment_index_t s : extra_segments) {
    const BigramSegmentCacheEntry& entry = GetOrComputeSegmentEntry(s);
    if (entry.saturated) {
      return make_saturated();
    }
    extra_entries.push_back(&entry);
    has_feature_tags = has_feature_tags || entry.has_feature_tags;
    for (uint32_t u : entry.cps) {
      all_codepoints.insert(u);
    }
    unigram_total += entry.unigram_total;
    bigram_total += entry.bigram_total;
    max_single_bound = std::max(max_single_bound, entry.max_single_bound);
    max_pair_bound = std::max(max_pair_bound, entry.max_pair_bound);
    extra_cp_count += entry.partial_totals.size();
  }

  size_t base_cp_count = base ? base->partial_totals.size() : 0;
  size_t total_cps = base_cp_count + extra_cp_count;
  if (all_codepoints.size() != total_cps) {
    return nullptr;
  }

  auto state = std::make_unique<MergedClauseState>();
  state->segments = full_segments;
  state->codepoints = std::move(all_codepoints);
  state->unigram_total = unigram_total;
  state->bigram_total = bigram_total;
  state->max_single_bound = max_single_bound;
  state->max_pair_bound = max_pair_bound;
  state->has_feature_tags = has_feature_tags;

  state->unigram_probs.reserve(total_cps);
  state->partial_totals.reserve(total_cps);
  if (base != nullptr) {
    state->unigram_probs.assign(base->unigram_probs.begin(),
                                base->unigram_probs.end());
    state->partial_totals.assign(base->partial_totals.begin(),
                                 base->partial_totals.end());
  }

  std::vector<CodepointItem> extra_valid;
  extra_valid.reserve(extra_cp_count);
  std::vector<CodepointItem> extra_invalid;
  for (size_t seg_idx = 0; seg_idx < extra_entries.size(); ++seg_idx) {
    const BigramSegmentCacheEntry& entry = *extra_entries[seg_idx];
    uint32_t offset = static_cast<uint32_t>(state->partial_totals.size());
    state->unigram_probs.insert(state->unigram_probs.end(),
                                entry.unigram_probs.begin(),
                                entry.unigram_probs.end());
    state->partial_totals.insert(state->partial_totals.end(),
                                 entry.partial_totals.begin(),
                                 entry.partial_totals.end());
    AppendEntryCodepoints(entry, offset, static_cast<uint32_t>(seg_idx),
                          extra_valid, extra_invalid);
  }
  std::sort(extra_valid.begin(), extra_valid.end(), CompareByRawId);

  auto accumulate_pair = [&](const CodepointItem& a, const CodepointItem& b,
                             double p_ij) {
    state->bigram_total += p_ij;
    state->partial_totals[a.flat_idx] += p_ij;
    state->partial_totals[b.flat_idx] += p_ij;
    state->max_pair_bound =
        std::max(a.unigram_prob + b.unigram_prob - p_ij, state->max_pair_bound);
    return state->max_pair_bound < 1.0;
  };

  if (extra_entries.size() > 1 &&
      !ForEachIntraSetPair(calculator_.frequencies_, extra_valid, extra_invalid,
                           accumulate_pair)) {
    state->saturated = true;
    state->codepoints_bound = ProbabilityBound(1.0, 1.0);
    return state;
  }

  if (base != nullptr) {
    if (!ForEachDisjointSetPair(calculator_.frequencies_, base->valid_items,
                                base->invalid_items, extra_valid, extra_invalid,
                                accumulate_pair)) {
      state->saturated = true;
      state->codepoints_bound = ProbabilityBound(1.0, 1.0);
      return state;
    }
    state->valid_items.resize(base->valid_items.size() + extra_valid.size());
    std::merge(base->valid_items.begin(), base->valid_items.end(),
               extra_valid.begin(), extra_valid.end(),
               state->valid_items.begin(), CompareByRawId);
    state->invalid_items.reserve(base->invalid_items.size() +
                                 extra_invalid.size());
    state->invalid_items.insert(state->invalid_items.end(),
                                base->invalid_items.begin(),
                                base->invalid_items.end());
    state->invalid_items.insert(state->invalid_items.end(),
                                extra_invalid.begin(), extra_invalid.end());
  } else {
    state->valid_items = std::move(extra_valid);
    state->invalid_items = std::move(extra_invalid);
  }

  if (!state->unigram_probs.empty()) {
    double min_p = (base != nullptr && !base->unigram_probs.empty())
                       ? base->min_unigram_prob
                       : state->unigram_probs.front();
    for (size_t i = base_cp_count; i < state->unigram_probs.size(); ++i) {
      min_p = std::min(min_p, state->unigram_probs[i]);
    }
    state->min_unigram_prob = min_p;
  }

  state->codepoints_bound = FinalizeKouniasBound(
      state->unigram_total, state->bigram_total, state->max_single_bound,
      state->max_pair_bound, state->unigram_probs, state->partial_totals,
      &state->max_partial_total);
  return state;
}

const BigramSharedBaseEvaluator::MergedClauseState*
BigramSharedBaseEvaluator::MaybeCacheCommonPrefix(
    const SegmentSet& segment_indices, const MergedClauseState* best_base,
    Span<const SegmentSet> recent_queries) const {
  if (segment_indices.size() < kMinSegmentsForClauseStateCache ||
      recent_queries.empty() ||
      (best_base != nullptr &&
       segment_indices.size() - best_base->segments.size() < 2)) {
    return best_base;
  }

  SegmentSet best_common;
  size_t min_common_size =
      best_base != nullptr ? best_base->segments.size() : 0;
  for (const SegmentSet& recent : recent_queries) {
    if (recent.size() < kMinSegmentsForClauseStateCache) {
      continue;
    }
    SegmentSet common = segment_indices;
    common.intersect(recent);
    if (common.size() >= kMinSegmentsForClauseStateCache &&
        common.size() * 2 >= segment_indices.size() &&
        common.size() > min_common_size &&
        common.size() > best_common.size()) {
      best_common = std::move(common);
    }
  }
  if (best_common.empty()) {
    return best_base;
  }

  const MergedClauseState* common_parent =
      (best_base != nullptr && best_base->segments.is_subset_of(best_common))
          ? best_base
          : nullptr;
  SegmentSet common_extra = best_common;
  if (common_parent != nullptr) {
    common_extra.subtract(common_parent->segments);
  }
  if (auto common_state =
          BuildClauseState(common_parent, best_common, common_extra)) {
    best_base = StoreInRingBuffer(cached_clause_states_,
                                  kMaxCachedClauseStates, next_evict_idx_,
                                  std::move(common_state), common_parent);
  }
  return best_base;
}

void BigramSharedBaseEvaluator::RecordRecentMergedQuery(
    const SegmentSet& segment_indices) const {
  for (const SegmentSet& existing : recent_merged_queries_) {
    if (existing == segment_indices) {
      return;
    }
  }
  if (recent_merged_queries_.size() < kMaxRecentMergedQueries) {
    recent_merged_queries_.push_back(segment_indices);
    return;
  }
  recent_merged_queries_[next_recent_merged_idx_] = segment_indices;
  next_recent_merged_idx_ =
      (next_recent_merged_idx_ + 1) % kMaxRecentMergedQueries;
}

const BigramSharedBaseEvaluator::MergedClauseState*
BigramSharedBaseEvaluator::GetOrBuildClauseState(
    const SegmentSet& segment_indices,
    std::unique_ptr<MergedClauseState>& temp_owner) const {
  auto [best_base, exact] = FindExactOrBestBaseState(segment_indices);
  if (exact) {
    last_shared_base_query_ = segment_indices;
    return best_base;
  }

  // If consecutive shared-base queries share a large common prefix (e.g.
  // testing base_patch OR candidate_k across many candidates), cache their
  // intersection once so subsequent queries extend by only the small delta.
  if (!last_shared_base_query_.empty()) {
    best_base = MaybeCacheCommonPrefix(
        segment_indices, best_base, Span<const SegmentSet>(&last_shared_base_query_, 1));
  }
  last_shared_base_query_ = segment_indices;
  if (best_base != nullptr && best_base->segments == segment_indices) {
    return best_base;
  }

  SegmentSet extra = segment_indices;
  if (best_base != nullptr) {
    extra.subtract(best_base->segments);
  }
  std::unique_ptr<MergedClauseState> state =
      BuildClauseState(best_base, segment_indices, extra);
  if (!state) {
    return nullptr;
  }
  if (segment_indices.size() >= kMinSegmentsForClauseStateCache) {
    return StoreInRingBuffer(cached_clause_states_, kMaxCachedClauseStates,
                             next_evict_idx_, std::move(state), best_base);
  }
  temp_owner = std::move(state);
  return temp_owner.get();
}

std::optional<ProbabilityBound>
BigramSharedBaseEvaluator::TryComputeMergedFromCache(
    const SegmentSet& segment_indices) const {
  if (segment_indices.size() < kMinSegmentsForClauseStateCache ||
      cached_clause_states_.empty()) {
    return std::nullopt;
  }

  auto [best_base, exact] = FindExactOrBestBaseState(segment_indices);
  if (exact) {
    return StateBoundWithFeatureTags(*best_base, segment_indices);
  }
  if (best_base == nullptr) {
    return std::nullopt;
  }
  if (best_base->saturated) {
    return ProbabilityBound(1.0, 1.0);
  }

  segment_cache_.SyncSize();
  SegmentSet extra = segment_indices;
  extra.subtract(best_base->segments);
  CodepointSet all_codepoints = best_base->codepoints;
  bool has_feature_tags = best_base->has_feature_tags;
  for (segment_index_t s : extra) {
    const BigramSegmentCacheEntry& entry = GetOrComputeSegmentEntry(s);
    if (entry.saturated) {
      return ProbabilityBound(1.0, 1.0);
    }
    has_feature_tags = has_feature_tags || entry.has_feature_tags;
    for (uint32_t u : entry.cps) {
      all_codepoints.insert(u);
    }
  }

  btree_set<hb_tag_t> feature_tags = has_feature_tags
                                         ? CollectFeatureTags(segment_indices)
                                         : btree_set<hb_tag_t>{};
  auto& cache_entry = calculator_.cache_[all_codepoints];
  if (cache_entry.has_value()) {
    return calculator_.ApplyFeatureTags(feature_tags, *cache_entry);
  }

  if (!in_conjunctive_eval_ && extra.size() >= 2) {
    const MergedClauseState* refined = MaybeCacheCommonPrefix(
        segment_indices, best_base, recent_merged_queries_);
    RecordRecentMergedQuery(segment_indices);
    if (refined != best_base) {
      best_base = refined;
      if (best_base->saturated) {
        cache_entry = ProbabilityBound(1.0, 1.0);
        return *cache_entry;
      }
      if (best_base->segments == segment_indices) {
        cache_entry = best_base->codepoints_bound;
        return calculator_.ApplyFeatureTags(feature_tags, *cache_entry);
      }
      extra = segment_indices;
      extra.subtract(best_base->segments);
    }
  }

  std::unique_ptr<MergedClauseState> state =
      BuildClauseState(best_base, segment_indices, extra);
  if (!state) {
    SubsetDefinition union_def;
    union_def.codepoints = all_codepoints;
    cache_entry = calculator_.ComputeSegmentEntry(union_def).codepoints_bound;
    return calculator_.ApplyFeatureTags(feature_tags, *cache_entry);
  }
  cache_entry = state->codepoints_bound;
  return calculator_.ApplyFeatureTags(feature_tags, *cache_entry);
}

ProbabilityBound
BigramSharedBaseEvaluator::ComputeDisjointMergedWithPrefixCache(
    const SegmentSet& segment_indices,
    Span<const BigramSegmentCacheEntry* const> entries, size_t total_codepoints,
    double unigram_total, double bigram_total, double max_single_bound,
    double max_pair_bound) const {
  if (!in_conjunctive_eval_ &&
      segment_indices.size() >= kMinSegmentsForClauseStateCache) {
    SyncEpoch();
    const MergedClauseState* prefix = MaybeCacheCommonPrefix(
        segment_indices, nullptr, recent_merged_queries_);
    RecordRecentMergedQuery(segment_indices);
    if (prefix != nullptr) {
      if (prefix->saturated) {
        return ProbabilityBound(1.0, 1.0);
      }
      if (prefix->segments == segment_indices) {
        return prefix->codepoints_bound;
      }
      SegmentSet extra = segment_indices;
      extra.subtract(prefix->segments);
      if (auto state = BuildClauseState(prefix, segment_indices, extra)) {
        return state->codepoints_bound;
      }
    }
  }
  return ComputeDisjointMergedBound(calculator_.frequencies_, entries,
                                    total_codepoints, unigram_total,
                                    bigram_total, max_single_bound,
                                    max_pair_bound);
}

std::unique_ptr<BigramSharedBaseEvaluator::SharedBaseCrossSummary>
BigramSharedBaseEvaluator::BuildCrossSummary(
    const MergedClauseState& base_state, const SegmentSet& union_extra) const {
  if (union_extra.size() > kMaxCrossTableExtraSegments) {
    return nullptr;
  }

  segment_cache_.SyncSize();
  auto summary = std::make_unique<SharedBaseCrossSummary>();
  summary->base_segments = base_state.segments;
  summary->union_extra = union_extra;
  summary->extra_seg_map.reserve(union_extra.size());

  uint32_t seg_ordinal = 0;
  for (segment_index_t s : union_extra) {
    const BigramSegmentCacheEntry& entry = GetOrComputeSegmentEntry(s);
    ExtraSegInfo info;
    info.saturated = entry.saturated;
    info.has_feature_tags = entry.has_feature_tags;
    if (entry.saturated) {
      summary->extra_seg_map[s] = info;
      continue;
    }
    uint32_t offset = static_cast<uint32_t>(summary->total_u_cps);
    uint32_t count = static_cast<uint32_t>(entry.cp_ids.size());
    info.seg_ordinal = seg_ordinal;
    info.u_count = count;
    info.unigram_total = entry.unigram_total;
    info.bigram_total = entry.bigram_total;
    info.max_single_bound = entry.max_single_bound;
    info.max_pair_bound = entry.max_pair_bound;
    if (!entry.unigram_probs.empty()) {
      info.min_unigram_prob = *std::min_element(entry.unigram_probs.begin(),
                                                entry.unigram_probs.end());
    }
    summary->extra_seg_map[s] = info;

    for (uint32_t cp : entry.cps) {
      summary->union_extra_cps.insert(cp);
    }
    AppendEntryCodepoints(entry, offset, seg_ordinal, summary->u_valid,
                          summary->u_invalid);
    summary->total_u_cps += count;
    ++seg_ordinal;
  }
  summary->num_u_segs = seg_ordinal;

  if (summary->total_u_cps > kMaxCrossTableExtraCodepoints ||
      summary->union_extra_cps.size() != summary->total_u_cps ||
      summary->union_extra_cps.intersects(base_state.codepoints)) {
    return nullptr;
  }

  std::sort(summary->u_valid.begin(), summary->u_valid.end(), CompareByRawId);

  const size_t n_u = summary->total_u_cps;
  const size_t m_u = summary->num_u_segs;
  summary->u_base_partial_sum.assign(n_u, 0.0);
  summary->base_summary.bigram_sum.assign(m_u, 0.0);
  summary->base_summary.max_pair.assign(m_u, 0.0);
  summary->seg_pair_bigram_sum.assign(m_u * m_u, 0.0);
  summary->seg_pair_max_pair_bound.assign(m_u * m_u, 0.0);

  const UnicodeFrequencies& freqs = calculator_.frequencies_;
  ForEachDisjointSetPair(
      freqs, base_state.valid_items, base_state.invalid_items, summary->u_valid,
      summary->u_invalid,
      [&](const CodepointItem& b, const CodepointItem& u, double p_ij) {
        summary->u_base_partial_sum[u.flat_idx] += p_ij;
        summary->base_summary.bigram_sum[u.seg_idx] += p_ij;
        summary->base_summary.max_pair[u.seg_idx] =
            std::max(summary->base_summary.max_pair[u.seg_idx],
                     b.unigram_prob + u.unigram_prob - p_ij);
        return true;
      });
  summary->base_summary.FinalizePerSegment(
      m_u, summary->u_valid, summary->u_invalid, summary->u_base_partial_sum);

  ForEachIntraSetPair(
      freqs, summary->u_valid, summary->u_invalid,
      [&](const CodepointItem& a, const CodepointItem& b, double p_ij) {
        summary->seg_pair_bigram_sum[a.seg_idx * m_u + b.seg_idx] += p_ij;
        summary->seg_pair_bigram_sum[b.seg_idx * m_u + a.seg_idx] += p_ij;
        double pair_b = a.unigram_prob + b.unigram_prob - p_ij;
        if (pair_b >
            summary->seg_pair_max_pair_bound[a.seg_idx * m_u + b.seg_idx]) {
          summary->seg_pair_max_pair_bound[a.seg_idx * m_u + b.seg_idx] =
              pair_b;
          summary->seg_pair_max_pair_bound[b.seg_idx * m_u + a.seg_idx] =
              pair_b;
        }
        return true;
      });
  return summary;
}

std::optional<BigramSharedBaseEvaluator::BaseToExtraSummary>
BigramSharedBaseEvaluator::ExtendCrossSummaryWithDiff(
    const SharedBaseCrossSummary& prev, const SegmentSet& diff_base) const {
  segment_cache_.SyncSize();
  std::vector<CodepointItem> diff_valid;
  std::vector<CodepointItem> diff_invalid;
  for (segment_index_t s : diff_base) {
    const BigramSegmentCacheEntry& entry = GetOrComputeSegmentEntry(s);
    // Segments already in prev.union_extra cannot appear in any clause's extra
    // set (extra = clause - shared_base), so only check overlap for segments
    // outside prev.union_extra.
    if (!prev.union_extra.contains(s)) {
      for (uint32_t cp : entry.cps) {
        if (prev.union_extra_cps.contains(cp)) {
          return std::nullopt;
        }
      }
    }
    AppendEntryCodepoints(entry, 0, 0, diff_valid, diff_invalid);
  }
  std::sort(diff_valid.begin(), diff_valid.end(), CompareByRawId);

  std::vector<double> u_base_partial_sum = prev.u_base_partial_sum;
  BaseToExtraSummary out;
  out.bigram_sum = prev.base_summary.bigram_sum;
  out.max_pair = prev.base_summary.max_pair;
  ForEachDisjointSetPair(
      calculator_.frequencies_, diff_valid, diff_invalid, prev.u_valid,
      prev.u_invalid,
      [&](const CodepointItem& b, const CodepointItem& u, double p_ij) {
        u_base_partial_sum[u.flat_idx] += p_ij;
        out.bigram_sum[u.seg_idx] += p_ij;
        out.max_pair[u.seg_idx] = std::max(
            out.max_pair[u.seg_idx], b.unigram_prob + u.unigram_prob - p_ij);
        return true;
      });
  out.FinalizePerSegment(prev.num_u_segs, prev.u_valid, prev.u_invalid,
                         u_base_partial_sum);
  return out;
}

const BigramSharedBaseEvaluator::SharedBaseCrossSummary*
BigramSharedBaseEvaluator::ResolveCrossSummary(
    const SegmentSet& shared_base, const MergedClauseState& base_state,
    const SegmentSet& union_extra,
    std::optional<BaseToExtraSummary>& out_extended,
    const BaseToExtraSummary*& out_base_to_extra) const {
  SyncEpoch();
  const SharedBaseCrossSummary* best_cross = nullptr;
  bool exact_cross = false;
  for (const auto& cached : cached_cross_summaries_) {
    if (!union_extra.is_subset_of(cached->union_extra)) continue;
    if (cached->base_segments == shared_base) {
      best_cross = cached.get();
      exact_cross = true;
      break;
    }
    if (cached->base_segments.size() < shared_base.size() &&
        (best_cross == nullptr ||
         cached->base_segments.size() > best_cross->base_segments.size()) &&
        cached->base_segments.is_subset_of(shared_base)) {
      best_cross = cached.get();
    }
  }

  // Anchor and cache on a tight strict-subset MergedClauseState when available
  // so sibling candidates (base_patch OR cand_k) extend by only the small diff.
  if (!exact_cross &&
      (best_cross == nullptr ||
       shared_base.size() - best_cross->base_segments.size() >= 2)) {
    const MergedClauseState* anchor_base = nullptr;
    for (const auto& state : cached_clause_states_) {
      size_t sz = state->segments.size();
      if (state->saturated || sz < kMinSegmentsForClauseStateCache ||
          sz >= shared_base.size() || shared_base.size() - sz > 4) {
        continue;
      }
      if (best_cross != nullptr && sz <= best_cross->base_segments.size()) {
        continue;
      }
      if ((anchor_base == nullptr || sz > anchor_base->segments.size()) &&
          state->segments.is_subset_of(shared_base)) {
        anchor_base = state.get();
      }
    }
    if (anchor_base != nullptr) {
      if (auto built = BuildCrossSummary(*anchor_base, union_extra)) {
        best_cross =
            StoreInRingBuffer(cached_cross_summaries_, kMaxCachedCrossSummaries,
                              next_cross_evict_idx_, std::move(built));
      }
    }
  }

  if (exact_cross) {
    out_base_to_extra = &best_cross->base_summary;
    return best_cross;
  }
  if (best_cross != nullptr) {
    SegmentSet diff_base = shared_base;
    diff_base.subtract(best_cross->base_segments);
    out_extended = ExtendCrossSummaryWithDiff(*best_cross, diff_base);
    if (!out_extended.has_value()) {
      return nullptr;
    }
    out_base_to_extra = &*out_extended;
    return best_cross;
  }
  auto built = BuildCrossSummary(base_state, union_extra);
  if (!built) {
    return nullptr;
  }
  const SharedBaseCrossSummary* summary =
      StoreInRingBuffer(cached_cross_summaries_, kMaxCachedCrossSummaries,
                        next_cross_evict_idx_, std::move(built));
  out_base_to_extra = &summary->base_summary;
  return summary;
}

std::optional<ProbabilityBound>
BigramSharedBaseEvaluator::TryComputeConjunctive(
    Span<const SegmentSet> clauses, Span<const uint32_t> order,
    absl::FunctionRef<ProbabilityBound(const SegmentSet&)> fallback_merged)
    const {
  if (clauses.size() < 4 || clauses[order[0]].size() < kMinSharedBaseSegments) {
    return std::nullopt;
  }

  SegmentSet shared_base = clauses[order[0]];
  for (size_t i = 1;
       i < order.size() && shared_base.size() >= kMinSharedBaseSegments; ++i) {
    shared_base.intersect(clauses[order[i]]);
  }
  if (shared_base.size() < kMinSharedBaseSegments) {
    return std::nullopt;
  }

  std::unique_ptr<MergedClauseState> temp_owner;
  const MergedClauseState* base_state =
      GetOrBuildClauseState(shared_base, temp_owner);
  if (base_state == nullptr) {
    return std::nullopt;
  }
  if (base_state->saturated) {
    return ProbabilityBound(1.0, 1.0);
  }
  if (!calculator_.frequencies_.PairsBoundedByUnigrams()) {
    return std::nullopt;
  }

  SegmentSet union_extra;
  size_t total_extra_occurrences = 0;
  for (uint32_t idx : order) {
    SegmentSet diff = clauses[idx];
    diff.subtract(shared_base);
    total_extra_occurrences += diff.size();
    union_extra.union_set(diff);
  }

  // Only build a U x U cross-summary when extra segments are non-empty and
  // reused across multiple clauses; otherwise per-clause evaluation is faster.
  if (union_extra.empty() || union_extra.size() > kMaxCrossTableExtraSegments ||
      union_extra.size() * 2 > total_extra_occurrences) {
    return std::nullopt;
  }

  std::optional<BaseToExtraSummary> extended_summary;
  const BaseToExtraSummary* base_to_extra = nullptr;
  const SharedBaseCrossSummary* summary = ResolveCrossSummary(
      shared_base, *base_state, union_extra, extended_summary, base_to_extra);
  if (summary == nullptr) {
    return std::nullopt;
  }

  const size_t n_base = base_state->partial_totals.size();
  const size_t m_u = summary->num_u_segs;

  struct ClauseExtraSeg {
    uint32_t ord;
    double unigram_total;
    double intra_partial_upper;
  };
  // Prevent fallback_merged calls inside the clause loop from inserting into
  // cached_clause_states_ (which could evict `base_state`) or disturbing
  // single-clause prefix tracking.
  struct ScopedBoolFlag {
    bool& flag;
    explicit ScopedBoolFlag(bool& f) : flag(f) { flag = true; }
    ~ScopedBoolFlag() { flag = false; }
  };
  ScopedBoolFlag conjunctive_guard(in_conjunctive_eval_);

  InlinedVector<ClauseExtraSeg, 16> clause_segs;
  ConjunctiveBoundAccumulator acc;

  for (uint32_t idx : order) {
    if (acc.IsZero()) {
      return ProbabilityBound(0.0, 0.0);
    }
    const SegmentSet& clause = clauses[idx];
    if (acc.LowerBoundIsZero() &&
        ClauseCanBeSkipped(clause, acc.MinOfMaxes())) {
      continue;
    }

    SegmentSet extra = clause;
    extra.subtract(shared_base);
    if (extra.empty()) {
      acc.Add(StateBoundWithFeatureTags(*base_state, clause));
      continue;
    }

    bool clause_saturated = false;
    bool has_feature_tags = base_state->has_feature_tags;
    double extra_unigram_total = 0.0;
    double bigram_total = base_state->bigram_total;
    double max_single_bound = base_state->max_single_bound;
    double max_pair_bound = base_state->max_pair_bound;
    double max_base_delta_sum = 0.0;
    double max_deficit = base_state->max_partial_total;
    bool has_any_cp = (n_base > 0);
    double min_any_unigram = has_any_cp ? base_state->min_unigram_prob : 0.0;
    size_t n_e = 0;
    clause_segs.clear();

    for (segment_index_t s : extra) {
      const ExtraSegInfo& info = summary->extra_seg_map.at(s);
      if (info.saturated) {
        clause_saturated = true;
        break;
      }
      has_feature_tags = has_feature_tags || info.has_feature_tags;
      uint32_t ord = info.seg_ordinal;
      if (base_to_extra->max_pair[ord] >= 1.0) {
        clause_saturated = true;
        break;
      }
      extra_unigram_total += info.unigram_total;
      bigram_total += info.bigram_total + base_to_extra->bigram_sum[ord];
      max_single_bound = std::max(max_single_bound, info.max_single_bound);
      max_pair_bound =
          std::max(max_pair_bound,
                   std::max(info.max_pair_bound, base_to_extra->max_pair[ord]));
      max_base_delta_sum +=
          std::min(info.unigram_total, base_to_extra->bigram_sum[ord]);
      double intra_upper = 0.0;
      if (info.u_count > 0) {
        max_deficit = std::max(max_deficit, base_to_extra->max_deficit[ord]);
        intra_upper =
            std::max(0.0, std::min(info.bigram_total,
                                   info.unigram_total - info.min_unigram_prob));
        min_any_unigram = has_any_cp
                              ? std::min(min_any_unigram, info.min_unigram_prob)
                              : info.min_unigram_prob;
        has_any_cp = true;
        n_e += info.u_count;
      }
      clause_segs.push_back({ord, info.unigram_total, intra_upper});
    }

    if (clause_saturated) {
      acc.Add(ProbabilityBound(1.0, 1.0));
      continue;
    }

    // Because P(u, v) <= P(v), adding extra segments can only increase
    // unigram_total - partial_total(x) for every x in B, and for x in sa it is
    // bounded below by base_state->unigram_total - max_deficit.
    double min_upper_margin = base_state->unigram_total - max_deficit;
    if (acc.LowerBoundIsZero() &&
        min_upper_margin >= acc.MinOfMaxes() + 1e-12) {
      continue;
    }

    const size_t m_e = clause_segs.size();
    double max_extra_partial_upper = 0.0;
    for (size_t i = 0; i < m_e && !clause_saturated; ++i) {
      uint32_t sa = clause_segs[i].ord;
      const double* bi_row = summary->seg_pair_bigram_sum.data() + sa * m_u;
      const double* pair_row =
          summary->seg_pair_max_pair_bound.data() + sa * m_u;
      double sa_partial_upper =
          base_to_extra->max_partial[sa] + clause_segs[i].intra_partial_upper;
      for (size_t j = 0; j < m_e; ++j) {
        if (j == i) continue;
        uint32_t sb = clause_segs[j].ord;
        sa_partial_upper += std::min(clause_segs[j].unigram_total, bi_row[sb]);
        if (j > i) {
          bigram_total += bi_row[sb];
          if (pair_row[sb] > max_pair_bound) {
            max_pair_bound = pair_row[sb];
            if (max_pair_bound >= 1.0) {
              clause_saturated = true;
              break;
            }
          }
        }
      }
      max_extra_partial_upper =
          std::max(max_extra_partial_upper, sa_partial_upper);
    }

    if (clause_saturated) {
      acc.Add(ProbabilityBound(1.0, 1.0));
      continue;
    }

    const double unigram_total =
        base_state->unigram_total + extra_unigram_total;
    const size_t total_n = n_base + n_e;
    double ds_full = DawsonSankoffBound(unigram_total, bigram_total);
    double lower_known = std::clamp(
        std::max({ds_full, max_pair_bound, max_single_bound}), 0.0, 1.0);
    double max_any_partial_upper =
        std::max(base_state->max_partial_total + max_base_delta_sum,
                 max_extra_partial_upper);

    bool lower_exact =
        (total_n < 4) || (lower_known >= 1.0) ||
        (DawsonSankoffBound(unigram_total - min_any_unigram,
                            bigram_total - max_any_partial_upper) +
             1e-12 <=
         lower_known);
    bool upper_is_one = (min_upper_margin >= 1.0 + 1e-12) ||
                        (unigram_total - max_any_partial_upper >= 1.0 + 1e-12);
    bool upper_is_lower =
        (unigram_total - base_state->max_partial_total <= lower_known - 1e-12);
    bool upper_exact = (total_n <= 1) || upper_is_one || upper_is_lower;

    ProbabilityBound b;
    if (lower_exact && upper_exact) {
      ProbabilityBound codepoints_bound;
      if (total_n == 0) {
        codepoints_bound = ProbabilityBound(0.0, 0.0);
      } else if (total_n == 1) {
        codepoints_bound = ProbabilityBound(max_single_bound, max_single_bound);
      } else {
        codepoints_bound =
            ProbabilityBound(lower_known, upper_is_one ? 1.0 : lower_known);
      }
      b = has_feature_tags ? calculator_.ApplyFeatureTags(
                                 CollectFeatureTags(clause), codepoints_bound)
                           : codepoints_bound;
    } else {
      b = fallback_merged(clause);
    }

    acc.Add(b);
  }

  return acc.Result();
}

}  // namespace ift::freq
