#include "ift/freq/bigram_probability_calculator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/inlined_vector.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/bigram_shared_base_evaluator.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/probability_calculator.h"
#include "ift/freq/segment_probability_cache.h"
#include "ift/freq/unicode_frequencies.h"

using absl::btree_set;
using absl::InlinedVector;
using absl::Span;
using absl::StatusOr;
using ift::common::CodepointSet;
using ift::common::SegmentSet;
using ift::encoder::Segment;
using ift::encoder::segment_index_t;
using ift::encoder::SegmentList;
using ift::encoder::SubsetDefinition;

namespace ift::freq {

BigramProbabilityCalculator::BigramProbabilityCalculator(
    UnicodeFrequencies frequencies, size_t max_cache_size)
    : frequencies_(std::move(frequencies)),
      cache_("bigram probability", max_cache_size) {}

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
        double Pij =
            frequencies_.ProbabilityForIds(id_i, entry.cp_ids[j], p_i, p_j);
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
      entry.codepoints_bound = BigramSharedBaseEvaluator::FinalizeKouniasBound(
          entry.unigram_total, entry.bigram_total, entry.max_single_bound,
          entry.max_pair_bound, entry.unigram_probs, entry.partial_totals);
    }
  }

  entry.bound =
      ApplyFeatureTags(definition.feature_tags, entry.codepoints_bound);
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

ProbabilityBound BigramProbabilityCalculator::ComputeConjunctiveProbability(
    const std::vector<ProbabilityBound>& bounds) const {
  // Here we don't have access to pair probabilities between the segments so we
  // use a bound that relies only on the individual probabilities:
  //
  // sum(P(Si)) - (n - 1) <= P(intersection) <= min(P(Si))
  //
  // For the segments we actually have probability bounds, so use the segment
  // min for the lower bound calc and the segment max for the upper bound calc.
  BigramSharedBaseEvaluator::ConjunctiveBoundAccumulator acc;
  for (const auto& bound : bounds) {
    acc.Add(bound);
  }
  return acc.Result();
}

class BigramSegmentProbabilityCalculator final
    : public SegmentProbabilityCalculator {
 public:
  BigramSegmentProbabilityCalculator(
      std::shared_ptr<const BigramProbabilityCalculator> calculator,
      SegmentProbabilityCache<
          BigramProbabilityCalculator::BigramSegmentCacheEntry>
          segment_cache)
      : calculator_(std::move(calculator)),
        segment_cache_(std::move(segment_cache)),
        shared_base_evaluator_(*calculator_, segment_cache_) {}

  ProbabilityBound ComputeProbability(
      segment_index_t segment_index) const override {
    return GetOrComputeSegmentEntry(segment_index).bound;
  }

  double ComputeMinMergedProbability(
      segment_index_t segment_index) const override {
    return GetOrComputeSegmentEntry(segment_index).monotone_min_bound;
  }

  ProbabilityBound ComputeConjunctiveProbability(
      const std::vector<ProbabilityBound>& bounds) const override {
    return calculator_->ComputeConjunctiveProbability(bounds);
  }

  ProbabilityBound ComputeMergedProbability(
      const SegmentSet& segment_indices) const override {
    if (segment_indices.empty()) {
      return ProbabilityBound(1.0, 1.0);
    }
    if (segment_indices.size() == 1) {
      return ComputeProbability(*segment_indices.min());
    }

    // Ensure segment_cache_ does not reallocate while collecting entry
    // pointers.
    segment_cache_.SyncSize();

    if (auto cached =
            shared_base_evaluator_.TryComputeMergedFromCache(segment_indices);
        cached.has_value()) {
      return *cached;
    }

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
      if (entry.saturated) {
        return ProbabilityBound(1.0, 1.0);
      }
      entries.push_back(&entry);
      has_feature_tags = has_feature_tags || entry.has_feature_tags;
      for (uint32_t u : entry.cps) {
        all_codepoints.insert(u);
      }
      unigram_total += entry.unigram_total;
      bigram_total += entry.bigram_total;
      max_single_bound = std::max(max_single_bound, entry.max_single_bound);
      max_pair_bound = std::max(max_pair_bound, entry.max_pair_bound);
      num_partial_totals += entry.partial_totals.size();
    }

    btree_set<hb_tag_t> feature_tags = has_feature_tags
                                           ? CollectFeatureTags(segment_indices)
                                           : btree_set<hb_tag_t>{};
    auto& cache_entry = calculator_->cache_[all_codepoints];
    if (cache_entry.has_value()) {
      return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
    }

    if (all_codepoints.size() != num_partial_totals) {
      // Segments share at least one codepoint; fall back to computing on the
      // deduplicated union so shared codepoints are not double-counted.
      SubsetDefinition union_def;
      union_def.codepoints = all_codepoints;
      cache_entry =
          calculator_->ComputeSegmentEntry(union_def).codepoints_bound;
      return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
    }

    if (num_partial_totals > 8) {
      cache_entry = shared_base_evaluator_.ComputeDisjointMergedWithPrefixCache(
          segment_indices, entries, num_partial_totals, unigram_total,
          bigram_total, max_single_bound, max_pair_bound);
      return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
    }

    InlinedVector<double, 8> unigram_probs;
    InlinedVector<double, 8> partial_totals;
    InlinedVector<size_t, 8> offsets;
    unigram_probs.reserve(num_partial_totals);
    partial_totals.reserve(num_partial_totals);
    offsets.reserve(entries.size());
    for (const auto* entry : entries) {
      offsets.push_back(partial_totals.size());
      unigram_probs.insert(unigram_probs.end(), entry->unigram_probs.begin(),
                           entry->unigram_probs.end());
      partial_totals.insert(partial_totals.end(), entry->partial_totals.begin(),
                            entry->partial_totals.end());
    }
    for (size_t a = 0; a < entries.size(); ++a) {
      for (size_t b = a + 1; b < entries.size(); ++b) {
        const BigramSegmentCacheEntry& ea = *entries[a];
        const BigramSegmentCacheEntry& eb = *entries[b];
        double* pa = partial_totals.data() + offsets[a];
        double* pb = partial_totals.data() + offsets[b];
        for (size_t i = 0; i < ea.cps.size(); ++i) {
          double p_i = ea.unigram_probs[i];
          for (size_t j = 0; j < eb.cps.size(); ++j) {
            double p_j = eb.unigram_probs[j];
            double p_ij = calculator_->frequencies_.ProbabilityForIds(
                ea.cp_ids[i], eb.cp_ids[j], p_i, p_j);
            bigram_total += p_ij;
            pa[i] += p_ij;
            pb[j] += p_ij;
            max_pair_bound = std::max(p_i + p_j - p_ij, max_pair_bound);
            if (max_pair_bound >= 1.0) {
              cache_entry = ProbabilityBound(1.0, 1.0);
              return *cache_entry;
            }
          }
        }
      }
    }

    cache_entry = BigramSharedBaseEvaluator::FinalizeKouniasBound(
        unigram_total, bigram_total, max_single_bound, max_pair_bound,
        unigram_probs, partial_totals);
    return calculator_->ApplyFeatureTags(feature_tags, *cache_entry);
  }

  StatusOr<ProbabilityBound> ComputeConjunctiveClauseProbability(
      Span<const SegmentSet> clauses) const override {
    if (clauses.empty()) {
      return ProbabilityBound(1.0, 1.0);
    }

    InlinedVector<uint32_t, 32> order(clauses.size());
    for (uint32_t i = 0; i < clauses.size(); ++i) {
      if (clauses[i].empty()) {
        return absl::InternalError("Unexpected empty disjunctive group.");
      }
      order[i] = i;
    }

    if (clauses.size() == 1) {
      const SegmentSet& c = clauses[0];
      return (c.size() > 1) ? ComputeMergedProbability(c)
                            : ComputeProbability(*c.min());
    }

    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
      return clauses[a].size() < clauses[b].size();
    });

    if (auto res = shared_base_evaluator_.TryComputeConjunctive(
            clauses, order,
            [this](const SegmentSet& clause) {
              return ComputeMergedProbability(clause);
            });
        res.has_value()) {
      return *res;
    }

    BigramSharedBaseEvaluator::ConjunctiveBoundAccumulator acc;
    for (uint32_t idx : order) {
      if (acc.IsZero()) {
        return ProbabilityBound(0.0, 0.0);
      }
      const SegmentSet& clause = clauses[idx];
      ProbabilityBound b;
      if (clause.size() == 1) {
        b = ComputeProbability(*clause.min());
      } else {
        if (acc.LowerBoundIsZero() &&
            ClauseCanBeSkipped(clause, acc.MinOfMaxes())) {
          continue;
        }
        b = ComputeMergedProbability(clause);
      }
      acc.Add(b);
    }

    return acc.Result();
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

  bool ClauseCanBeSkipped(const SegmentSet& clause, double min_of_maxes) const {
    for (segment_index_t s : clause) {
      if (ComputeMinMergedProbability(s) >= min_of_maxes) {
        return true;
      }
    }
    return false;
  }

  btree_set<hb_tag_t> CollectFeatureTags(
      const SegmentSet& segment_indices) const {
    btree_set<hb_tag_t> feature_tags;
    for (segment_index_t s : segment_indices) {
      const auto& seg_tags =
          segment_cache_.Segments().at(s).Definition().feature_tags;
      feature_tags.insert(seg_tags.begin(), seg_tags.end());
    }
    return feature_tags;
  }

  std::shared_ptr<const BigramProbabilityCalculator> calculator_;
  mutable SegmentProbabilityCache<BigramSegmentCacheEntry> segment_cache_;
  BigramSharedBaseEvaluator shared_base_evaluator_;
};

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
