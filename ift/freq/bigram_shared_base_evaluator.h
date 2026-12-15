#ifndef IFT_FREQ_BIGRAM_SHARED_BASE_EVALUATOR_H_
#define IFT_FREQ_BIGRAM_SHARED_BASE_EVALUATOR_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/types/span.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/encoder/types.h"
#include "ift/freq/bigram_probability_calculator.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/segment_probability_cache.h"
#include "ift/freq/unicode_frequencies.h"

namespace ift::freq {

// Caches shared-base clause states and segment-level cross-bigram summaries
// across repeated conjunctive queries (e.g. testing base_patch OR candidate_k
// across many candidates), enabling O(|extra_segs|^2) evaluation of clauses
// sharing a large common base B.
class BigramSharedBaseEvaluator {
 public:
  using BigramSegmentCacheEntry =
      BigramProbabilityCalculator::BigramSegmentCacheEntry;

  // Incrementally combines conjunctive clause bounds using the Fréchet bound:
  //   sum(P(Si)) - (n - 1) <= P(intersection) <= min(P(Si))
  // while exposing intermediate state for early short-circuiting and skipping.
  class ConjunctiveBoundAccumulator {
   public:
    void Add(ProbabilityBound bound) {
      sum_min_ += bound.Min();
      ++count_;
      min_of_maxes_ = std::min(min_of_maxes_, bound.Max());
    }

    bool IsZero() const { return min_of_maxes_ == 0.0; }

    bool LowerBoundIsZero() const {
      return static_cast<double>(count_) - sum_min_ >= 1.0 + 1e-12;
    }

    double MinOfMaxes() const { return min_of_maxes_; }

    ProbabilityBound Result() const {
      double min_prob = std::clamp(sum_min_ - static_cast<double>(count_) + 1.0,
                                   0.0, min_of_maxes_);
      return ProbabilityBound(min_prob, min_of_maxes_);
    }

   private:
    double sum_min_ = 0.0;
    double min_of_maxes_ = 1.0;
    size_t count_ = 0;
  };

  BigramSharedBaseEvaluator(
      const BigramProbabilityCalculator& calculator,
      SegmentProbabilityCache<BigramSegmentCacheEntry>& segment_cache);
  ~BigramSharedBaseEvaluator();

  static ProbabilityBound FinalizeKouniasBound(
      double unigram_total, double bigram_total, double max_single_bound,
      double max_pair_bound, absl::Span<const double> unigram_probs,
      absl::Span<const double> partial_totals,
      double* out_max_partial = nullptr);

  // Computes the codepoints Kounias bound for a set of pairwise-disjoint
  // segment entries using sorted CSR row scans.
  static ProbabilityBound ComputeDisjointMergedBound(
      const UnicodeFrequencies& frequencies,
      absl::Span<const BigramSegmentCacheEntry* const> entries,
      size_t total_codepoints, double unigram_total, double bigram_total,
      double max_single_bound, double max_pair_bound);

  // Attempts to compute the merged probability for `segment_indices` using a
  // cached MergedClauseState (exact hit or subset extension). Never inserts
  // one-off candidate extensions into the clause state cache, and only
  // discovers tighter common prefixes on a calculator cache miss outside of
  // TryComputeConjunctive fallbacks.
  std::optional<ProbabilityBound> TryComputeMergedFromCache(
      const ift::common::SegmentSet& segment_indices) const;

  // Computes the codepoints Kounias bound for a disjoint segment merge after a
  // calculator cache miss, caching any repeated common prefix across recent
  // large queries so subsequent single-clause / small-CNF candidate sweeps can
  // hit TryComputeMergedFromCache.
  ProbabilityBound ComputeDisjointMergedWithPrefixCache(
      const ift::common::SegmentSet& segment_indices,
      absl::Span<const BigramSegmentCacheEntry* const> entries,
      size_t total_codepoints, double unigram_total, double bigram_total,
      double max_single_bound, double max_pair_bound) const;

  // Attempts to evaluate a conjunctive query whose clauses share a large base
  // using cached MergedClauseState + SharedBaseCrossSummary tables. Falls back
  // to `fallback_merged` for individual clauses whose Kounias bound depends on
  // per-codepoint partials, or returns std::nullopt to let the caller run its
  // standard per-clause loop.
  std::optional<ProbabilityBound> TryComputeConjunctive(
      absl::Span<const ift::common::SegmentSet> clauses,
      absl::Span<const uint32_t> order,
      absl::FunctionRef<ProbabilityBound(const ift::common::SegmentSet&)>
          fallback_merged) const;

 private:
  struct MergedClauseState;
  struct BaseToExtraSummary;
  struct SharedBaseCrossSummary;

  const BigramSegmentCacheEntry& GetOrComputeSegmentEntry(
      ift::encoder::segment_index_t segment_index) const;
  void SyncEpoch() const;
  ProbabilityBound StateBoundWithFeatureTags(
      const MergedClauseState& state,
      const ift::common::SegmentSet& segment_indices) const;
  bool ClauseCanBeSkipped(const ift::common::SegmentSet& clause,
                          double min_of_maxes) const;
  absl::btree_set<hb_tag_t> CollectFeatureTags(
      const ift::common::SegmentSet& segment_indices) const;

  std::pair<const MergedClauseState*, bool> FindExactOrBestBaseState(
      const ift::common::SegmentSet& segment_indices) const;
  std::unique_ptr<MergedClauseState> BuildClauseState(
      const MergedClauseState* base,
      const ift::common::SegmentSet& full_segments,
      const ift::common::SegmentSet& extra_segments) const;
  const MergedClauseState* MaybeCacheCommonPrefix(
      const ift::common::SegmentSet& segment_indices,
      const MergedClauseState* best_base,
      absl::Span<const ift::common::SegmentSet> recent_queries) const;
  void RecordRecentMergedQuery(
      const ift::common::SegmentSet& segment_indices) const;
  const MergedClauseState* GetOrBuildClauseState(
      const ift::common::SegmentSet& segment_indices,
      std::unique_ptr<MergedClauseState>& temp_owner) const;

  std::unique_ptr<SharedBaseCrossSummary> BuildCrossSummary(
      const MergedClauseState& base_state,
      const ift::common::SegmentSet& union_extra) const;
  std::optional<BaseToExtraSummary> ExtendCrossSummaryWithDiff(
      const SharedBaseCrossSummary& prev,
      const ift::common::SegmentSet& diff_base) const;
  const SharedBaseCrossSummary* ResolveCrossSummary(
      const ift::common::SegmentSet& shared_base,
      const MergedClauseState& base_state,
      const ift::common::SegmentSet& union_extra,
      std::optional<BaseToExtraSummary>& out_extended,
      const BaseToExtraSummary*& out_base_to_extra) const;

  const BigramProbabilityCalculator& calculator_;
  SegmentProbabilityCache<BigramSegmentCacheEntry>& segment_cache_;
  mutable uint64_t cached_states_epoch_ = 0;
  mutable std::vector<std::unique_ptr<MergedClauseState>> cached_clause_states_;
  mutable size_t next_evict_idx_ = 0;
  mutable ift::common::SegmentSet last_shared_base_query_;
  mutable std::vector<ift::common::SegmentSet> recent_merged_queries_;
  mutable size_t next_recent_merged_idx_ = 0;
  mutable bool in_conjunctive_eval_ = false;
  mutable std::vector<std::unique_ptr<SharedBaseCrossSummary>>
      cached_cross_summaries_;
  mutable size_t next_cross_evict_idx_ = 0;
};

}  // namespace ift::freq

#endif  // IFT_FREQ_BIGRAM_SHARED_BASE_EVALUATOR_H_
