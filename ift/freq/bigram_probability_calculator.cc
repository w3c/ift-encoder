#include "ift/freq/bigram_probability_calculator.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/inlined_vector.h"
#include "absl/status/statusor.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/probability_calculator.h"
#include "ift/freq/segment_probability_cache.h"

using absl::btree_set;
using absl::InlinedVector;
using absl::StatusOr;
using ift::common::CodepointSet;
using ift::common::SegmentSet;
using ift::encoder::Segment;
using ift::encoder::segment_index_t;
using ift::encoder::SegmentList;
using ift::encoder::SubsetDefinition;

namespace ift::freq {

class BigramSegmentProbabilityCalculator final
    : public SegmentProbabilityCalculator {
 public:
  BigramSegmentProbabilityCalculator(
      std::shared_ptr<const BigramProbabilityCalculator> calculator,
      SegmentProbabilityCache<
          BigramProbabilityCalculator::BigramSegmentCacheEntry>
          segment_cache)
      : calculator_(std::move(calculator)),
        segment_cache_(std::move(segment_cache)) {}

  ProbabilityBound ComputeProbability(
      segment_index_t segment_index) const override {
    return GetOrComputeSegmentEntry(segment_index).bound;
  }

  double ComputeMinMergedProbability(
      segment_index_t segment_index) const override {
    return GetOrComputeSegmentEntry(segment_index).monotone_min_bound;
  }

  ProbabilityBound ComputeMergedProbability(
      const SegmentSet& segment_indices) const override;

  ProbabilityBound ComputeConjunctiveProbability(
      const std::vector<ProbabilityBound>& bounds) const override {
    return calculator_->ComputeConjunctiveProbability(bounds);
  }

 private:
  using BigramSegmentCacheEntry =
      BigramProbabilityCalculator::BigramSegmentCacheEntry;

  const BigramSegmentCacheEntry& GetOrComputeSegmentEntry(
      segment_index_t segment_index) const {
    return segment_cache_.GetOrCompute(
        segment_index, [this](const Segment& segment) {
          return calculator_->ComputeSegmentEntry(segment.Definition());
        });
  }

  std::shared_ptr<const BigramProbabilityCalculator> calculator_;
  mutable SegmentProbabilityCache<BigramSegmentCacheEntry> segment_cache_;
};

BigramProbabilityCalculator::BigramProbabilityCalculator(
    UnicodeFrequencies frequencies, size_t max_cache_size)
    : frequencies_(std::move(frequencies)),
      cache_("bigram probability", max_cache_size) {}

static double DawsonSankoffBound(double unigram_total, double bigram_total) {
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

static ProbabilityBound KouniasBound(
  double unigram_total,
  double max_partial_bigram_total,
  double max_single_bound,
  double max_pair_bound,
  double dawson_sankoff_bound
) {
  // The bounds calculations are based on Kounias (1968):
  // https://projecteuclid.org/journals/annals-of-mathematical-statistics/volume-39/issue-6/Bounds-for-the-Probability-of-a-Union-with-Applications/10.1214/aoms/1177698049.full

  // Eq. 3 says we can find a lower bound by computing max(sum(Pi) - sum(Pij))
  // for all possible subsets (J) of the individual events. That's prohibitively
  // expensive in general, so we evaluate |J| = 1, |J| = 2, and Dawson-Sankoff
  // bounds on |J| = n and (for n >= 4) |J| = n - 1.
  //
  // So a lower bound is given by the greater of:
  // - Largest individual codepoint probability (Eq. 3, |J| = 1): max_i P_i
  // - Best pair probability (Eq. 3, |J| = 2): max_{i<j}(P_i + P_j - P_{ij})
  // - Dawson-Sankoff bound (Eq. 8): 2*(B + C)/(2 + rho) - 2*C/(1 + rho),
  //   where B = sum(P_i), C = sum_{i<j}(P_{ij}), and rho = floor(2*C / B).
  //   With k = rho + 1 this simplifies to 2*(B - C/k)/(k + 1), avoiding
  //   cancellation and reducing identically to B - C when k = 1.
  //   Evaluated over the full set (|J| = n) and, for n >= 4, all leave-one-out
  //   subsets (|J| = n - 1 with B_{-k} = B - P_k and
  //   C_{-k} = C - sum_{i!=k} P_{k,i}).
  double lower = std::clamp(
      std::max({dawson_sankoff_bound, max_pair_bound, max_single_bound}),
      0.0, 1.0);

  // An upper bound is given by Eq. (4):
  // min(sum(P_i) - max_{k=1..n} [ sum_{i!=k}(P_{k,i}) ], 1)
  double upper = std::max(
      std::min(unigram_total - max_partial_bigram_total, 1.0),
      lower);
  return ProbabilityBound(lower, upper);
}

ProbabilityBound BigramProbabilityCalculator::ApplyFeatureTags(
    const btree_set<hb_tag_t>& feature_tags,
    ProbabilityBound codepoints_bound) const {
  if (feature_tags.empty()) {
    return codepoints_bound;
  }

  // Since we don't have conjunctive frequencies between codepoints/features
  // and features/features use a simple disjunctive bound for incorporating
  // layout feature probabilities.
  double feature_min = 0.0;
  double feature_sum = 0.0;
  for (hb_tag_t tag : feature_tags) {
    double p = frequencies_.ProbabilityForLayoutTag(tag);
    feature_min = std::max(feature_min, p);
    feature_sum += p;
  }
  double t_max = std::min(1.0, feature_sum);

  return ProbabilityBound(std::max(codepoints_bound.Min(), feature_min),
                          std::min(1.0, codepoints_bound.Max() + t_max));
}

BigramProbabilityCalculator::BigramSegmentCacheEntry
BigramProbabilityCalculator::ComputeSegmentEntry(
    const SubsetDefinition& definition) const {
  BigramSegmentCacheEntry entry;
  if (definition.Empty()) {
    entry.codepoints_bound = ProbabilityBound(1.0, 1.0);
    entry.bound = ProbabilityBound(1.0, 1.0);
    entry.monotone_min_bound = 1.0;
    entry.saturated = true;
    return entry;
  }

  entry.has_feature_tags = !definition.feature_tags.empty();

  unsigned n = definition.codepoints.size();
  entry.cps.reserve(n);
  entry.cp_ids.reserve(n);
  entry.unigram_probs.reserve(n);
  entry.partial_totals.resize(n, 0.0);

  for (unsigned cp : definition.codepoints) {
    UnicodeFrequencies::CodepointId cp_id = frequencies_.LookupCodepointId(cp);
    double P_cp = frequencies_.ProbabilityForId(cp_id);
    entry.cps.push_back(cp);
    entry.cp_ids.push_back(cp_id);
    entry.unigram_probs.push_back(P_cp);
    entry.unigram_total += P_cp;
    entry.max_single_bound = std::max(P_cp, entry.max_single_bound);
  }

  if (entry.max_single_bound >= 1.0) {
    entry.codepoints_bound = ProbabilityBound(1.0, 1.0);
    entry.saturated = true;
  } else if (n <= 1) {
    entry.codepoints_bound =
        ProbabilityBound(entry.max_single_bound, entry.max_single_bound);
  } else {
    for (unsigned i = 0; i < n; i++) {
      UnicodeFrequencies::CodepointId id_i = entry.cp_ids[i];
      double p_i = entry.unigram_probs[i];
      for (unsigned j = i + 1; j < n; j++) {
        double p_j = entry.unigram_probs[j];
        double Pij = frequencies_.ProbabilityForIds(
                                        id_i, entry.cp_ids[j], p_i, p_j);
        entry.bigram_total += Pij;
        entry.partial_totals[i] += Pij;
        entry.partial_totals[j] += Pij;

        entry.max_pair_bound = std::max(p_i + p_j - Pij, entry.max_pair_bound);
        if (entry.max_pair_bound >= 1.0) {
          entry.codepoints_bound = ProbabilityBound(1.0, 1.0);
          entry.saturated = true;
          break;
        }
      }
      if (entry.saturated) {
        break;
      }
    }

    if (!entry.saturated) {
      double max_partial_bigram_total = 0.0;
      double dawson_sankoff_bound =
          DawsonSankoffBound(entry.unigram_total, entry.bigram_total);
      for (unsigned i = 0; i < n; i++) {
        double partial_total = entry.partial_totals[i];
        max_partial_bigram_total =
            std::max(partial_total, max_partial_bigram_total);
        if (n >= 4) {
          dawson_sankoff_bound = std::max(
              dawson_sankoff_bound,
              DawsonSankoffBound(entry.unigram_total - entry.unigram_probs[i],
                                 entry.bigram_total - partial_total));
        }
      }
      entry.codepoints_bound = KouniasBound(
          entry.unigram_total, max_partial_bigram_total,
          entry.max_single_bound, entry.max_pair_bound, dawson_sankoff_bound);
    }
  }

  entry.bound = ApplyFeatureTags(definition.feature_tags, entry.codepoints_bound);
  if (entry.saturated) {
    entry.monotone_min_bound = 1.0;
  } else {
    entry.monotone_min_bound =
        ApplyFeatureTags(
            definition.feature_tags,
            ProbabilityBound(
                std::max(entry.max_single_bound, entry.max_pair_bound), 1.0))
            .Min();
  }
  return entry;
}

ProbabilityBound BigramProbabilityCalculator::ComputeProbability(
    const SubsetDefinition& definition) const {
  return ComputeSegmentEntry(definition).bound;
}

ProbabilityBound BigramSegmentProbabilityCalculator::ComputeMergedProbability(
    const SegmentSet& segment_indices) const {
  if (segment_indices.empty()) {
    return ProbabilityBound(1.0, 1.0);
  }
  if (segment_indices.size() == 1) {
    return ComputeProbability(*segment_indices.min());
  }

  // Note: the incremental cross-pair accumulation below assumes that segments
  // are pairwise disjoint (enforced in ClosureGlyphSegmenter::ValidateInput).
  // If segments do overlap (checked via all_codepoints.size() !=
  // num_partial_totals), we fall back to computing on the deduplicated union so
  // shared codepoints are not double-counted.

  // Like ComputeSegmentEntry() this also utilizes kounias bounds to compute
  // a probability bound. As a starting point we use the various totals
  // collected per segment in the segment_cache_. These are then augmented
  // with any missing inter segment codepoint pairs.

  // Ensure segment_cache_ does not reallocate while collecting entry pointers.
  segment_cache_.SyncSize();

  double unigram_total = 0.0;
  double bigram_total = 0.0;
  double max_single_bound = 0.0;
  double max_pair_bound = 0.0;
  CodepointSet all_codepoints;
  bool has_feature_tags = false;
  size_t num_partial_totals = 0;

  InlinedVector<const BigramSegmentCacheEntry*, 8> entries;
  entries.reserve(segment_indices.size());

  for (segment_index_t s : segment_indices) {
    const BigramSegmentCacheEntry& entry = GetOrComputeSegmentEntry(s);

    // Note: entry pointer is stable for this call because SyncSize() was called
    // upfront and SegmentList does not change during ComputeMergedProbability.
    entries.push_back(&entry);
    if (entry.saturated) {
      // Since this is a union the bound must be [1, 1]
      return ProbabilityBound(1.0, 1.0);
    }

    if (entry.has_feature_tags) {
      has_feature_tags = true;
    }

    for (uint32_t u : entry.cps) {
      all_codepoints.insert(u);
    }

    unigram_total += entry.unigram_total;
    bigram_total += entry.bigram_total;
    max_single_bound = std::max(max_single_bound, entry.max_single_bound);
    max_pair_bound = std::max(max_pair_bound, entry.max_pair_bound);
    num_partial_totals += entry.partial_totals.size();
  }

  btree_set<hb_tag_t> feature_tags;
  if (has_feature_tags) {
    for (segment_index_t s : segment_indices) {
      const auto& seg_tags =
          segment_cache_.Segments().at(s).Definition().feature_tags;
      feature_tags.insert(seg_tags.begin(), seg_tags.end());
    }
  }

  auto& cache_entry = calculator_->cache_[all_codepoints];
  if (cache_entry.has_value()) {
    return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
  }

  if (all_codepoints.size() != num_partial_totals) {
    // Segments share at least one codepoint; fall back to computing on the
    // deduplicated union so shared codepoints are not double-counted and
    // cache_[all_codepoints] is not poisoned.
    SubsetDefinition union_def;
    union_def.codepoints = all_codepoints;
    cache_entry = calculator_->ComputeSegmentEntry(union_def).codepoints_bound;
    return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
  }

  InlinedVector<double, 256> partial_totals;
  partial_totals.reserve(num_partial_totals);
  InlinedVector<size_t, 8> offsets;
  offsets.reserve(entries.size());

  for (const auto* entry : entries) {
    offsets.push_back(partial_totals.size());
    partial_totals.insert(partial_totals.end(), entry->partial_totals.begin(),
                          entry->partial_totals.end());
  }

  // All of the bigram sums within each segment are already captured in the
  // cached segment entries; we only need to accumulate the cross-segment pairs for:
  // - partial totals
  // - max pair bound
  // - bigram totals
  size_t num_segments = entries.size();
  for (size_t a = 0; a < num_segments; a++) {
    size_t n_a = entries[a]->cps.size();
    if (n_a == 0) {
      continue;
    }
    for (size_t b = a + 1; b < num_segments; b++) {
      size_t n_b = entries[b]->cps.size();
      if (n_b == 0) {
        continue;
      }

      // Iterate the smaller segment on the outer loop so the inner loop has a
      // larger trip count and accumulates outer partial totals in a register.
      size_t outer_idx = (n_a <= n_b) ? a : b;
      size_t inner_idx = (n_a <= n_b) ? b : a;
      const BigramSegmentCacheEntry& outer = *entries[outer_idx];
      const BigramSegmentCacheEntry& inner = *entries[inner_idx];
      double* partials_outer = partial_totals.data() + offsets[outer_idx];
      double* partials_inner = partial_totals.data() + offsets[inner_idx];
      size_t n_outer = outer.cps.size();
      size_t n_inner = inner.cps.size();

      for (size_t i = 0; i < n_outer; i++) {
        UnicodeFrequencies::CodepointId id_i = outer.cp_ids[i];
        double p_i = outer.unigram_probs[i];
        double partial_i_delta = 0.0;
        for (size_t j = 0; j < n_inner; j++) {
          double p_j = inner.unigram_probs[j];
          double Pij = calculator_->frequencies_.ProbabilityForIds(
              id_i, inner.cp_ids[j], p_i, p_j);
          bigram_total += Pij;
          partial_i_delta += Pij;
          partials_inner[j] += Pij;

          max_pair_bound = std::max(p_i + p_j - Pij, max_pair_bound);
          if (max_pair_bound >= 1.0) {
            cache_entry = ProbabilityBound(1.0, 1.0);
            return *cache_entry;
          }
        }
        partials_outer[i] += partial_i_delta;
      }
    }
  }

  double max_partial_bigram_total = 0.0;
  double dawson_sankoff_bound =
      DawsonSankoffBound(unigram_total, bigram_total);
  if (num_partial_totals >= 4) {
    size_t idx = 0;
    for (const auto* entry : entries) {
      for (double p_k : entry->unigram_probs) {
        double partial_total = partial_totals[idx++];
        max_partial_bigram_total =
            std::max(partial_total, max_partial_bigram_total);
        dawson_sankoff_bound = std::max(
            dawson_sankoff_bound,
            DawsonSankoffBound(unigram_total - p_k,
                               bigram_total - partial_total));
      }
    }
  } else {
    for (double partial_total : partial_totals) {
      max_partial_bigram_total =
          std::max(partial_total, max_partial_bigram_total);
    }
  }

  cache_entry = KouniasBound(unigram_total, max_partial_bigram_total,
                             max_single_bound, max_pair_bound,
                             dawson_sankoff_bound);

  return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
}

ProbabilityBound BigramProbabilityCalculator::ComputeConjunctiveProbability(
    const std::vector<ProbabilityBound>& bounds) const {
  // Here we don't have access to pair probabilities between the segments so we
  // use a bound that relies only on the individual probabilities:
  //
  // sum(P(Si)) - (n - 1) <= P(intersection) <= min(P(Si))
  //
  // For the segments we actually have probability bounds, so use the segment
  // min for the lower bound calc and the segment max for the upper bound calc.
  double sum = 0.0;
  double min_of_maxes = 1.0;
  for (const auto& bound : bounds) {
    sum += bound.Min();
    if (bound.Max() < min_of_maxes) {
      min_of_maxes = bound.Max();
    }
  }
  double min_prob =
      std::clamp(sum - (double)bounds.size() + 1.0, 0.0, min_of_maxes);
  return ProbabilityBound(min_prob, min_of_maxes);
}

StatusOr<std::unique_ptr<SegmentProbabilityCalculator>>
BigramProbabilityCalculator::BindToSegmentsImpl(
    std::shared_ptr<const ProbabilityCalculator> self,
    std::shared_ptr<const SegmentList> segments) const {
  auto cache = TRY(SegmentProbabilityCache<BigramSegmentCacheEntry>::Create(
      std::move(segments)));
  return std::make_unique<BigramSegmentProbabilityCalculator>(
      std::static_pointer_cast<const BigramProbabilityCalculator>(
          std::move(self)),
      std::move(cache));
}

}  // namespace ift::freq
