#include "ift/encoder/merger.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "ift/common/int_set.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/candidate_merge.h"
#include "ift/encoder/invalidation_set.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"

using absl::btree_map;
using absl::btree_set;
using absl::flat_hash_map;
using absl::flat_hash_set;
using absl::Status;
using absl::StatusOr;
using ift::common::GlyphSet;
using ift::common::SegmentSet;

ABSL_FLAG(bool, record_merged_size_reductions, false,
          "When enabled the merger will record the percent size reductions of "
          "each assessed merge.");

namespace ift::encoder {

bool Merger::ShouldRecordMergedSizeReductions() const {
  return absl::GetFlag(FLAGS_record_merged_size_reductions);
}

Merger::CachedAggregateProbability Merger::ComputeAggregateProbability(
    segment_index_t segment_index) const {
  double total = 0.0;
  double min_total = 0.0;
  for (const auto& calculator : segment_calculators_) {
    auto bound = calculator->ComputeProbability(segment_index);
    total += bound.Value();
    min_total += calculator->ComputeMinMergedProbability(segment_index);
  }
  return CachedAggregateProbability{.value = total, .min = min_total};
}

void Merger::EnsurePatchSizeCacheValid() const {
  if (exclusive_sizes_dirty_ ||
      cached_patch_size_cache_ != context_->patch_size_cache.get()) {
    size_t num_segments = Context().SegmentationInfo().Segments().size();
    cached_exclusive_size_.assign(num_segments, UINT32_MAX);
    cached_base_overhead_ = std::nullopt;
    cached_patch_size_cache_ = context_->patch_size_cache.get();
    exclusive_sizes_dirty_ = false;
  }
}

StatusOr<uint32_t> Merger::ComputeAndCacheExclusivePatchSize(
    segment_index_t segment_index) const {
  EnsurePatchSizeCacheValid();
  if (cached_exclusive_size_.at(segment_index) != UINT32_MAX) {
    return cached_exclusive_size_.at(segment_index);
  }

  const auto& glyphs = context_->glyph_groupings.ExclusiveGlyphs(segment_index);
  uint32_t size = 0;
  if (!glyphs.empty()) {
    size = TRY(context_->patch_size_cache->GetPatchSize(glyphs));
  }
  cached_exclusive_size_.at(segment_index) = size;
  return size;
}

StatusOr<uint32_t> Merger::ComputeAndCacheBasePatchOverhead() const {
  EnsurePatchSizeCacheValid();
  if (cached_base_overhead_.has_value()) {
    return *cached_base_overhead_;
  }
  uint32_t overhead = TRY(context_->patch_size_cache->GetPatchSize({}));
  cached_base_overhead_ = overhead;
  return overhead;
}

StatusOr<double> Merger::AggregateProbability(
    const ActivationCondition& condition) const {
  if (condition.IsUnitary()) {
    return AggregateProbability(*condition.conditions().at(0).min());
  }

  uint64_t current_epoch =
      Context().SegmentationInfo().Segments().CurrentEpoch();
  if (cached_condition_prob_epoch_ != current_epoch) {
    cached_condition_prob_.clear();
    cached_condition_prob_epoch_ = current_epoch;
  }

  if (const double* cached = cached_condition_prob_.Find(condition);
      cached != nullptr) {
    return *cached;
  }

  double total = 0.0;
  for (const auto& calculator : segment_calculators_) {
    total += TRY(condition.Probability(*calculator));
  }

  cached_condition_prob_.Put(condition, total);
  return total;
}

StatusOr<double> Merger::AggregateMergedProbability(
    const SegmentSet& merged_segments) const {
  double total = 0.0;
  for (const auto& calculator : segment_calculators_) {
    total += calculator->ComputeMergedProbability(merged_segments).Value();
  }
  return total;
}

StatusOr<double> Merger::AggregateMergedProbability(
    const ActivationCondition& condition, segment_index_t merged_segment_index,
    const SegmentSet& merged_segments) const {
  double total = 0.0;
  for (const auto& calculator : segment_calculators_) {
    total += TRY(condition.MergedProbability(merged_segment_index,
                                             merged_segments, *calculator));
  }
  return total;
}

StatusOr<std::optional<InvalidationSet>> Merger::TryNextMerge() {
  if (strategy_.IsNone()) {
    return std::nullopt;
  }

  // TODO(garretrieger): there's also the problem of overlapping scripts (eg.
  // CJK) that will need special casing. Very broad strokes idea is to assess
  // cost for each script individually and use the sum of the individual costs
  // as the overall cost.

  if (strategy_.UseCosts()) {
    auto modified = TRY(all_pairs_merger_.TryNextAllPairsMerge(*this));
    if (modified.has_value()) {
      return *modified;
    }
  }

  while (true) {
    segment_index_t base_segment_index;
    if (strategy_.UseCosts() &&
        !all_pairs_merger_.ActiveSegmentsByProb().empty()) {
      base_segment_index =
          all_pairs_merger_.ActiveSegmentsByProb().begin()->segment_index;
    } else if (!codepoint_ordered_segments_.empty()) {
      base_segment_index = codepoint_ordered_segments_.begin()->segment_index;
    } else if (!candidate_segments_.empty()) {
      base_segment_index = *candidate_segments_.cbegin();
    } else {
      break;
    }

    std::optional<InvalidationSet> modified;
    if (strategy_.UseCosts()) {
      modified = TRY(MergeSegmentWithCosts(base_segment_index));
    } else {
      modified = TRY(MergeSegmentWithHeuristic(base_segment_index));
    }

    if (modified.has_value()) {
      return *modified;
    }

    MarkFinished(base_segment_index);
  }

  // No more base merges remain, so we can start trying patch to patch merging
  // of non-exclusive patches.
  return TryNextPatchMerge();
}

StatusOr<std::optional<InvalidationSet>> Merger::TryNextPatchMerge() {
  if (!strategy_.UsePatchMerges() || !strategy_.UseCosts()) {
    return std::nullopt;
  }

  if (!candidate_patch_merge_glyphs_.has_value()) {
    candidate_patch_merge_glyphs_ = ComputeCandidatePatchMergeGlyphs(
        *context_, strategy_, inscope_segments_);
  }
  if (candidate_patch_merge_glyphs_->empty()) {
    return std::nullopt;
  }

  // Work through the candidate composite conditions in order of descending
  // probability.
  std::vector<std::pair<ActivationCondition, double>> ordered_candidates;
  ActivationCondition last_exclusive =
      ActivationCondition::exclusive_segment(UINT32_MAX, 0);
  for (auto it = Context().glyph_groupings.OrderedConditions().lower_bound(
           last_exclusive);
       it != Context().glyph_groupings.OrderedConditions().end(); ++it) {
    const auto& condition = **it;
    if (condition.IsExclusive()) {
      continue;
    }
    const GlyphSet& glyphs =
        Context().glyph_groupings.ConditionsAndGlyphs().at(condition);
    if (!glyphs.intersects(*candidate_patch_merge_glyphs_)) {
      continue;
    }
    ordered_candidates.emplace_back(condition,
                                    TRY(AggregateProbability(condition)));
  }
  std::sort(ordered_candidates.begin(), ordered_candidates.end(),
            [](const auto& a, const auto& b) {
              if (a.second != b.second) {
                return a.second > b.second;
              }
              return a.first < b.first;
            });

  while (!ordered_candidates.empty()) {
    ActivationCondition base = ordered_candidates.begin()->first;
    GlyphSet base_glyphs =
        Context().glyph_groupings.ConditionsAndGlyphs().at(base);

    auto invalidation = TRY(PatchMergeWithCosts(base, ordered_candidates));
    if (!invalidation.has_value()) {
      // No merges left for this base, remove it from the candidate list.
      ordered_candidates.erase(ordered_candidates.begin());
      candidate_patch_merge_glyphs_->subtract(base_glyphs);
    } else {
      return invalidation;
    }
  }

  return std::nullopt;
}

SegmentSet Merger::InitFontSegmentsToCheck(const SegmentSet& inscope) const {
  SegmentSet to_check = inscope;

  SegmentSet excluded = CutoffSegments();
  // Shared segments aren't subject to optimization cutoff. So only exclude
  // those in inscope_segments_ (which is all of the non-shared segments)
  excluded.intersect(inscope_segments_);
  to_check.subtract(excluded);

  return to_check;
}

StatusOr<SegmentSet> Merger::InitFontApplyProbabilityThreshold(
    size_t profile_index) const {
  const auto* profile = TRY(strategy_.GetProbabilityProfile(profile_index));
  const auto* calculator = TRY(SegmentProbabilityCalculator(profile_index));
  const auto& segments = Context().SegmentationInfo().Segments();

  SegmentSet inscope;
  uint32_t skipped = 0;
  if (profile->init_font_merge_probability_threshold.has_value()) {
    for (segment_index_t s : inscope_segments_for_init_move_) {
      const auto& seg = segments.at(s);
      if (seg.Definition().Empty()) {
        continue;
      }

      auto p = calculator->ComputeProbability(s).Value();
      if (p >= *profile->init_font_merge_probability_threshold) {
        inscope.insert(s);
      } else {
        skipped++;
      }
    }
  } else {
    inscope = inscope_segments_for_init_move_;
  }
  VLOG(0) << inscope.size() << " inscope segments, " << skipped
          << " skipped for being below the probability threshold.";

  return inscope;
}

Status Merger::CollectInitFontCandidates(
    const SegmentSet& segments, const SegmentSet& checked_segments,
    size_t profile_index, double threshold,
    std::vector<InitFontCandidate>& candidates) const {
  if (segments.empty()) {
    return absl::OkStatus();
  }

  const auto* calculator = TRY(SegmentProbabilityCalculator(profile_index));
  const auto& segment_defs = Context().SegmentationInfo().Segments();
  const auto& conditions_and_glyphs =
      Context().glyph_groupings.ConditionsAndGlyphs();
  const auto& inert_segments = Context().InertSegments();
  double best_case_reduction = Strategy().BestCaseSizeReductionFraction();
  double per_request_overhead = Strategy().NetworkOverheadCost();
  size_t initial_size = candidates.size();
  flat_hash_set<const ActivationCondition*> seen_conditions;

  for (segment_index_t s : segments) {
    if (segment_defs.at(s).Definition().Empty()) {
      continue;
    }
    for (const ActivationCondition* c :
         Context().glyph_groupings.TriggeringSegmentToConditions(s)) {
      if (!seen_conditions.insert(c).second) {
        continue;
      }
      if (!checked_segments.empty() && c->Intersects(checked_segments)) {
        continue;
      }

      double probability = TRY(c->Probability(*calculator));
      // Best-case delta for patch size S is
      //   (best_case_reduction - P) * S - P * per_request_overhead.
      // When P <= best_case_reduction, this is >= -P * per_request_overhead
      // for all S >= 0, so we can reject without sizing `glyphs`.
      if (probability <= best_case_reduction &&
          -probability * per_request_overhead >= threshold + 1e-9) {
        continue;
      }

      const GlyphSet& glyphs = conditions_and_glyphs.at(*c);
      uint32_t patch_size = TRY(
          Context().patch_size_cache_for_init_font->GetPatchSize(glyphs));
      double best_case_delta = CandidateMerge::ComputeBestCaseInitFontCostDelta(
          *this, probability, patch_size);
      VLOG(1) << "best case cost_delta for move of glyphs " << glyphs.ToString()
              << " to the initial font = " << best_case_delta;
      if (best_case_delta >= threshold) {
        continue;
      }

      bool is_inert = c->IsUnitary() &&
                      inert_segments.contains(*c->conditions().at(0).begin());
      candidates.push_back(InitFontCandidate{
          .condition = *c,
          .glyphs = glyphs,
          .probability = probability,
          .patch_size = patch_size,
          .best_case_delta = best_case_delta,
          .is_inert = is_inert,
      });
    }
  }

  if (candidates.size() > initial_size) {
    std::sort(candidates.begin(), candidates.end(),
              [](const InitFontCandidate& a, const InitFontCandidate& b) {
                if (a.best_case_delta != b.best_case_delta) {
                  return a.best_case_delta < b.best_case_delta;
                }
                return a.condition < b.condition;
              });
  }

  return absl::OkStatus();
}

StatusOr<std::optional<Merger::InitFontMove>> Merger::SelectInitFontBatchMove(
    uint32_t init_font_size, double threshold, bool inert_only,
    std::vector<InitFontCandidate>& candidates) {
  std::optional<InitFontMove> move = std::nullopt;
  size_t write = 0;
  for (size_t i = 0; i < candidates.size(); ++i) {
    InitFontCandidate& candidate = candidates[i];
    if (inert_only && !candidate.is_inert) {
      if (write != i) {
        candidates[write] = std::move(candidate);
      }
      ++write;
      continue;
    }

    double delta = TRY(CandidateMerge::ComputeInitFontCostDelta(
        *this, init_font_size, candidate.condition, candidate.glyphs,
        candidate.probability, candidate.patch_size,
        candidate.smallest_size_increase));
    if (delta < threshold) {
      if (!move.has_value()) {
        move = InitFontMove{};
      }
      move->cost_delta += delta;
      move->glyphs.union_set(candidate.glyphs);
    } else {
      if (write != i) {
        candidates[write] = std::move(candidate);
      }
      ++write;
    }
  }
  candidates.erase(candidates.begin() + write, candidates.end());
  return move;
}

StatusOr<SegmentSet> Merger::MoveSegmentsToInitFont(size_t profile_index) {
  const auto* profile = TRY(strategy_.GetProbabilityProfile(profile_index));
  if (!profile->init_font_merge_threshold.has_value()) {
    return absl::FailedPreconditionError(
        "Cannot be called when there is no merge threshold configured.");
  }

  VLOG(0) << "Checking if there are any segments which should be moved into "
             "the initial font (profile "
          << profile_index << ").";

  SegmentSet inscope = TRY(InitFontApplyProbabilityThreshold(profile_index));
  double threshold = *profile->init_font_merge_threshold;

  // Init move processing works in two phases:
  //
  // First is checking inert conditions in batch mode. Any inert conditions
  // below the threshold are moved to the init font in a single operation.
  // Because inert segments do not interact we can evaluate them against the
  // current init font and move them together.
  //
  // Once inert batch processing has no more moves left, processing moves on to
  // the remaining (non-inert) candidate conditions in batch passes.

  SegmentSet checked_segments;
  std::vector<InitFontCandidate> candidates;

  bool inert_only = true;
  VLOG(0) << " batch checking inert segments for move to init font.";
  do {
    SegmentSet to_check = InitFontSegmentsToCheck(inscope);
    SegmentSet new_segments = to_check;
    new_segments.subtract(checked_segments);
    if (!new_segments.empty()) {
      TRYV(CollectInitFontCandidates(new_segments, checked_segments,
                                     profile_index, threshold, candidates));
      checked_segments.union_set(new_segments);
    }

    uint32_t init_font_size =
        TRY(Context().patch_size_cache_for_init_font->GetPatchSize(
            Context().SegmentationInfo().InitFontGlyphs()));

    std::optional<InitFontMove> move = TRY(SelectInitFontBatchMove(
        init_font_size, threshold, inert_only, candidates));

    if (!move.has_value()) {
      if (inert_only) {
        inert_only = false;
        VLOG(0) << " switching to batch checking non-inert conditions.";
        continue;
      }
      // No more moves to make.
      break;
    }

    TRYV(ApplyInitFontMove(move->glyphs, move->cost_delta));
  } while (true);

  VLOG(0) << "Initial font now has "
          << Context().SegmentationInfo().InitFontGlyphs().size() << " glyphs";
  return inscope;
}

Status Merger::InitSegmentCalculators() {
  segment_calculators_.clear();
  segment_calculators_.reserve(strategy_.ProbabilityProfiles().size());
  auto segments = Context().SegmentationInfo().SharedSegments();
  for (const auto& profile : strategy_.ProbabilityProfiles()) {
    segment_calculators_.push_back(
        TRY(freq::ProbabilityCalculator::BindToSegments(
            TRY(profile.Calculator()), segments)));
  }
  return absl::OkStatus();
}

Status Merger::ReassignInitSubset() {
  candidate_segments_ =
      ComputeCandidateSegments(Context(), strategy_, inscope_segments_);
  candidate_patch_merge_glyphs_ = std::nullopt;
  InvalidateExclusivePatchSizes();
  TRYV(InitOptimizationCutoff());
  InitCodepointOrderedSegments();
  all_pairs_merger_ = AllPairsMerger();
  return absl::OkStatus();
}

uint32_t Merger::AssignMergedSegment(segment_index_t base,
                                     const SegmentSet& to_merge,
                                     const Segment& merged_segment,
                                     bool is_inert) {
  if (!is_inert) {
    exclusive_sizes_dirty_ = true;
  } else if (!exclusive_sizes_dirty_) {
    cached_exclusive_size_.at(base) = UINT32_MAX;
    for (segment_index_t s : to_merge) {
      cached_exclusive_size_.at(s) = UINT32_MAX;
    }
  }
  all_pairs_merger_.AssignMergedSegment(*this, base, to_merge);
  if (!codepoint_ordered_segments_.empty()) {
    const auto& segments = context_->SegmentationInfo().Segments();
    for (segment_index_t s : to_merge) {
      if (IsCodepointOrderedSegment(s)) {
        codepoint_ordered_segments_.erase(
            CodepointOrderedSegment(segments.at(s), s));
      }
    }
    if (IsCodepointOrderedSegment(base)) {
      codepoint_ordered_segments_.erase(
          CodepointOrderedSegment(segments.at(base), base));
      if (!merged_segment.Definition().Empty()) {
        codepoint_ordered_segments_.insert(
            CodepointOrderedSegment(merged_segment, base));
      }
    }
  }
  candidate_segments_.subtract(to_merge);
  candidate_segments_.insert(base);
  return Context().AssignMergedSegment(base, to_merge, merged_segment,
                                       is_inert);
}

SegmentSet Merger::ComputeCandidateSegments(
    SegmentationContext& context, const MergeStrategy& strategy,
    const SegmentSet& inscope_segments) {
  SegmentSet candidate_segments;

  if (inscope_segments.size() < context.SegmentationInfo().Segments().size()) {
    for (segment_index_t s : inscope_segments) {
      if (s < context.SegmentationInfo().Segments().size() &&
          !context.SegmentationInfo().Segments()[s].Definition().Empty()) {
        candidate_segments.insert(s);
      }
    }
  } else {
    for (segment_index_t s = 0;
         s < context.SegmentationInfo().Segments().size(); s++) {
      if (inscope_segments.contains(s) &&
          !context.SegmentationInfo().Segments()[s].Definition().Empty()) {
        candidate_segments.insert(s);
      }
    }
  }

  return candidate_segments;
}

Status Merger::InitOptimizationCutoff() {
  if (strategy_.UseCosts()) {
    optimization_cutoff_segment_ = TRY(ComputeSegmentCutoff());
    if (optimization_cutoff_segment_ <
        context_->SegmentationInfo().Segments().size()) {
      VLOG(1) << "Cutting off optimization at segment "
              << optimization_cutoff_segment_ << ", P("
              << optimization_cutoff_segment_ << ") = "
              << TRY(AggregateProbability(optimization_cutoff_segment_));
    } else {
      VLOG(1) << "No optimization cutoff.";
    }
  }
  return absl::OkStatus();
}

void Merger::InitCodepointOrderedSegments() {
  codepoint_ordered_segments_.clear();
  if (context_->GetTargetMode() != config::UNICODE_RANGE ||
      strategy_.IsNone()) {
    return;
  }
  const auto& segments = context_->SegmentationInfo().Segments();
  auto start_it =
      strategy_.UseCosts()
          ? candidate_segments_.lower_bound(optimization_cutoff_segment_)
          : candidate_segments_.begin();
  for (auto it = start_it; it != candidate_segments_.end(); ++it) {
    codepoint_ordered_segments_.insert(
        CodepointOrderedSegment(segments.at(*it), *it));
  }
}

StatusOr<segment_index_t> Merger::ComputeSegmentCutoff() const {
  // For this computation to keep things simple we consider only exclusive
  // segments.
  //
  // Since this is just meant to compute a rough cutoff point below which
  // probabilites are too small to have any real impact on the final costs,
  // considering only exclusive segments is good enough for this calculation and
  // significantly simplifies things.
  //
  // Costs are computed against all of the strategies probability calculators,
  // so the aggregate probability of each segment is used here. A segment which
  // is frequently used by at least one of the calculators will as a result be
  // kept above the cutoff.

  // First compute the total cost for all active segments
  double total_cost = 0.0;
  double overhead = strategy_.NetworkOverheadCost();
  for (segment_index_t s : candidate_segments_) {
    uint32_t patch_size = TRY(ExclusivePatchSize(s));
    if (patch_size == 0) {
      continue;
    }

    double size = patch_size;
    double probability = TRY(AggregateProbability(s));
    total_cost += probability * (size + overhead);
  }

  double cutoff_tail_cost = total_cost * strategy_.OptimizationCutoffFraction();
  segment_index_t previous_segment_index = UINT32_MAX;
  for (auto it = candidate_segments_.rbegin(); it != candidate_segments_.rend();
       it++) {
    segment_index_t s = *it;
    uint32_t patch_size = TRY(ExclusivePatchSize(s));
    if (patch_size == 0) {
      continue;
    }

    double size = patch_size;
    double probability = TRY(AggregateProbability(s));
    cutoff_tail_cost -= probability * (size + overhead);
    if (cutoff_tail_cost < 0.0) {
      // This segment puts us above the cutoff, so set the cutoff as the
      // previous segment.
      return previous_segment_index;
    }

    previous_segment_index = s;
  }

  return previous_segment_index;
}

StatusOr<std::optional<InvalidationSet>> Merger::MergeSegmentWithCosts(
    uint32_t base_segment_index) {
  // TODO(garretrieger): After forming an initial greedy based partition try
  //   to fine tune by randomly moving codepoints between the segments to
  //   see if further cost reductions can be realized. Can use a computaton
  //   budget to set a bound on how much time is spent here.

  auto base_segment_glyphs =
      context_->glyph_groupings.ExclusiveGlyphs(base_segment_index);
  if (base_segment_glyphs.empty()) {
    // This base segment has no exclusive glyphs, there's no need to to compute
    // merges.
    return std::nullopt;
  }

  const auto& base_segment =
      context_->SegmentationInfo().Segments()[base_segment_index];
  if (base_segment.MeetsMinimumGroupSize(strategy_.MinimumGroupSize())) {
    // Negative cost delta merges have already been exhausted by AllPairsMerger.
    return std::nullopt;
  }

  std::optional<CandidateMerge> smallest_candidate_merge;
  TRYV(CollectExclusiveCandidateMerges(base_segment_index,
                                       smallest_candidate_merge));

  if (context_->GetTargetMode() != config::UNICODE_RANGE) {
    // Under unicode range composite conditions get dropped, so no benefit
    // to trying to merge around them.
    TRYV(CollectCompositeCandidateMerges(base_segment_index,
                                         smallest_candidate_merge));
  }

  if (!smallest_candidate_merge.has_value()) {
    return std::nullopt;
  }

  return smallest_candidate_merge->Apply(*this);
}

StatusOr<std::optional<InvalidationSet>> Merger::PatchMergeWithCosts(
    const ActivationCondition& base,
    const std::vector<std::pair<ActivationCondition, double>>&
        ordered_candidates) {
  if (!strategy_.UsePatchMerges()) {
    return absl::InternalError("Patch merging is disabled.");
  }

  std::optional<CandidateMerge> smallest_candidate_merge = std::nullopt;
  if (base.EffectiveGroupSize(inscope_segments_) >=
      strategy_.MinimumGroupSize()) {
    // If minimum group size is met then we can filter non-negative candidates.
    smallest_candidate_merge = CandidateMerge::PatchMergeBaselineCandidate(0.0);
  }

  for (const auto& [next, probability] : ordered_candidates) {
    if (next == base) {
      continue;
    }

    std::optional<segment_index_t> min;
    for (const SegmentSet& clause : next.conditions()) {
      if (clause.is_subset_of(inscope_segments_)) {
        std::optional<segment_index_t> clause_min = clause.min();
        if (clause_min.has_value() &&
            (!min.has_value() || *clause_min < *min)) {
          min = clause_min;
        }
      }
    }
    if (smallest_candidate_merge.has_value() && min.has_value() &&
        min >= optimization_cutoff_segment_) {
      // This condition is below the optimization cutoff, so we won't evaluate
      // it unless we still need to select at least one candidate.
      continue;
    }

    auto candidate = TRY(CandidateMerge::AssessPatchMerge(
        *this, base, next, smallest_candidate_merge));
    if (candidate.has_value()) {
      smallest_candidate_merge = *candidate;
    }
  }

  if (!smallest_candidate_merge.has_value() ||
      smallest_candidate_merge->IsBaseline()) {
    // baseline was not beat, so don't apply.
    return std::nullopt;
  }

  return smallest_candidate_merge->Apply(*this);
}

double Merger::BestCaseInertProbabilityThreshold(
    uint32_t base_patch_size, double base_probability,
    double lowest_cost_delta) const {
  // Note: all probabilities here are aggregate probabilities (summed across
  // all of the strategies probability calculators), matching how cost deltas
  // are computed. The derivation below is unaffected since costs are linear in
  // the probabilities, but the resulting threshold is bounded by the maximum
  // aggregate probability instead of 1.0.
  //
  // The following assumptions are made:
  // - P(base) >= P(other)
  // - the best case merged size is max(base_size, other_size) + k
  //
  // Then if we start with the formula for the  cost delta of an inert merge:
  //
  // P(merged) * merged_size - P(base) * base_size - P(other) * other_size
  //
  // (here all sizes include the network overhead delta).
  //
  // And consider what valid values of P(merged), and other_size will produce
  // the lowest total delta we find that this happens when:
  // - P(merged) = P(base)
  // - other_size = base_size
  // - merged_size = base_size + k
  //
  // From that we find that the smallest possible delta is:
  //
  // min(cost delta) = P(base) * k - P(other) * base_size
  //
  // From which we find that:
  //
  // P(other) > (k * P(base) - lowest_cost_delta) / base_size
  base_patch_size += Strategy().NetworkOverheadCost();
  return std::min(MaxAggregateProbability(),
                  std::max(0.0, (((double)BEST_CASE_MERGE_SIZE_DELTA) *
                                     base_probability -
                                 lowest_cost_delta) /
                                    ((double)base_patch_size)));
}

Status Merger::CollectExclusiveCandidateMerges(
    uint32_t base_segment_index,
    std::optional<CandidateMerge>& smallest_candidate_merge) {
  uint32_t base_size = TRY(ExclusivePatchSize(base_segment_index));
  double base_probability = TRY(AggregateProbability(base_segment_index));

  double inert_threshold = -1.0;
  if (smallest_candidate_merge.has_value()) {
    inert_threshold = BestCaseInertProbabilityThreshold(
        base_size, base_probability, smallest_candidate_merge->CostDelta());
  }

  auto evaluate_candidate =
      [&](segment_index_t segment_index) -> StatusOr<bool> {
    if (segment_index == base_segment_index) {
      return true;
    }

    if (segment_index >= optimization_cutoff_segment_ &&
        smallest_candidate_merge.has_value()) {
      // We are at the optimization cutoff, so we won't evaluate any further
      // candidates beyond what is need to select at least one. Since a
      // candidate already exists, we can stop here.
      return false;
    }

    if (context_->InertSegments().contains(segment_index)) {
      double segment_probability = TRY(AggregateProbability(segment_index));
      if (segment_probability <= inert_threshold) {
        // Since iteration is in probability order from highest to lowest, once
        // one segment fails the threshold then we know all further ones will as
        // well.
        return false;
      }
    }

    auto segment_glyphs =
        context_->glyph_groupings.ExclusiveGlyphs(segment_index);
    if (segment_glyphs.empty()) {
      // This segment has no exclusive glyphs, so no need to consider it for a
      // merge.
      return true;
    }

    SegmentSet triggering_segments{segment_index};
    auto candidate_merge = TRY(CandidateMerge::AssessSegmentMerge(
        *this, base_segment_index, triggering_segments,
        smallest_candidate_merge));
    if (candidate_merge.has_value()) {
      smallest_candidate_merge = *candidate_merge;
      inert_threshold = BestCaseInertProbabilityThreshold(
          base_size, base_probability, smallest_candidate_merge->CostDelta());
    }
    return true;
  };

  for (const auto& entry : all_pairs_merger_.ActiveSegmentsByProb()) {
    if (!TRY(evaluate_candidate(entry.segment_index))) {
      break;
    }
  }
  if (!smallest_candidate_merge.has_value()) {
    if (!codepoint_ordered_segments_.empty()) {
      auto start_it = codepoint_ordered_segments_.lower_bound(
          CodepointOrderedSegment(
              context_->SegmentationInfo().Segments().at(base_segment_index),
              0));
      bool stopped = false;
      for (auto it = start_it; it != codepoint_ordered_segments_.end(); ++it) {
        if (!TRY(evaluate_candidate(it->segment_index))) {
          stopped = true;
          break;
        }
      }
      if (!stopped && !smallest_candidate_merge.has_value()) {
        for (auto it = codepoint_ordered_segments_.begin(); it != start_it;
             ++it) {
          if (!TRY(evaluate_candidate(it->segment_index))) {
            break;
          }
        }
      }
    } else {
      for (auto it =
               candidate_segments_.lower_bound(optimization_cutoff_segment_);
           it != candidate_segments_.end(); ++it) {
        if (!TRY(evaluate_candidate(*it))) {
          break;
        }
      }
    }
  }

  return absl::OkStatus();
}

bool Merger::MixesExclusiveAndNonExclusiveSegments(
    const SegmentSet& segments) const {
  bool seen_exclusive = false;
  bool seen_no_exclusive = false;
  const auto& groupings = context_->glyph_groupings;
  for (segment_index_t s : segments) {
    if (groupings.ExclusiveGlyphs(s).empty()) {
      seen_no_exclusive = true;
    } else {
      seen_exclusive = true;
    }
    if (seen_exclusive && seen_no_exclusive) {
      return true;
    }
  }
  return false;
}

Status Merger::CollectCompositeCandidateMerges(
    uint32_t base_segment_index,
    std::optional<CandidateMerge>& smallest_candidate_merge) {
  if (base_segment_index >= optimization_cutoff_segment_) {
    // We are at the optimization cutoff, so we won't evaluate any composite
    // candidates
    return absl::OkStatus();
  }

  // Composite conditions are always ordered after exclusive in the conditions
  // list. So start iteration from the last possible exclusive condition.
  ActivationCondition last_exclusive =
      ActivationCondition::exclusive_segment(UINT32_MAX, 0);

  btree_set<SegmentSet> unique_merge_sets;

  for (auto it = context_->glyph_groupings.OrderedConditions().lower_bound(
           last_exclusive);
       it != context_->glyph_groupings.OrderedConditions().end(); it++) {
    const auto& next_condition = **it;
    if (next_condition.IsExclusive()) {
      continue;
    }

    SegmentSet triggering_segments = next_condition.TriggeringSegments();
    if (!triggering_segments.contains(base_segment_index)) {
      continue;
    }

    std::optional<unsigned> min = triggering_segments.min();
    if (min.has_value() && min >= optimization_cutoff_segment_) {
      // Don't consider merges where all triggering segment are cutoff
      // the probability of these is too low to significantly impact overall
      // cost
      continue;
    }

    if (!triggering_segments.intersects(candidate_segments_) ||
        !triggering_segments.is_subset_of(inscope_segments_)) {
      // At least one active segment must be present, otherwise this is a
      // condition that's already been considered and rejected. Additionally,
      // all triggering segments must be inscope otherwise this merge crosses
      // merge group boundaries.
      continue;
    }

    triggering_segments.insert(base_segment_index);

    if (triggering_segments.size() == 2) {
      // base + another segment has already been checked by CollectExclusiveCandidateMerges.
      continue;
    }

    if (MixesExclusiveAndNonExclusiveSegments(triggering_segments)) {
      continue;
    }

    unique_merge_sets.insert(std::move(triggering_segments));
  }

  for (const auto& segments : unique_merge_sets) {
    auto candidate_merge = TRY(CandidateMerge::AssessSegmentMerge(
        *this, base_segment_index, segments,
        smallest_candidate_merge));
    if (candidate_merge.has_value()) {
      smallest_candidate_merge = *candidate_merge;
    }
  }

  return absl::OkStatus();
}

GlyphSet Merger::ComputeCandidatePatchMergeGlyphs(
    SegmentationContext& context, const MergeStrategy& strategy,
    const SegmentSet& inscope_segments) {
  GlyphSet out;
  SegmentSet active_inscope_segments =
      ComputeCandidateSegments(context, strategy, inscope_segments);

  ActivationCondition last_exclusive =
      ActivationCondition::exclusive_segment(UINT32_MAX, 0);
  for (auto it = context.glyph_groupings.OrderedConditions().lower_bound(
           last_exclusive);
       it != context.glyph_groupings.OrderedConditions().end(); it++) {
    const auto& condition = **it;

    if (condition.IsExclusive()) {
      continue;
    }

    bool has_active_inscope_clause = false;
    for (const SegmentSet& clause : condition.conditions()) {
      if (!clause.empty() && clause.is_subset_of(inscope_segments) &&
          clause.intersects(active_inscope_segments)) {
        has_active_inscope_clause = true;
        break;
      }
    }
    if (!has_active_inscope_clause) {
      // At least one clause must belong entirely to this merge group so that
      // patch merging only combines clauses within merge group boundaries.
      continue;
    }

    out.union_set(context.glyph_groupings.ConditionsAndGlyphs().at(condition));
  }
  return out;
}

StatusOr<std::optional<InvalidationSet>> Merger::MergeSegmentWithHeuristic(
    uint32_t base_segment_index) {
  auto base_segment_glyphs =
      context_->glyph_groupings.ExclusiveGlyphs(base_segment_index);
  if (base_segment_glyphs.empty()) {
    return std::nullopt;
  }

  const auto& base_segment =
      context_->SegmentationInfo().Segments().at(base_segment_index);
  if (base_segment.Definition().codepoints.empty() &&
      !base_segment.Definition().feature_tags.empty()) {
    // Don't heuristic merge feature only segments, these can sometimes have
    // exclusive glyphs but since they have significant interactions outside of
    // their exclusive glyphs it typically has poor outcomes to try and merge
    // these without cost analysis.
    return std::nullopt;
  }

  bool meets_min_group_size =
      base_segment.MeetsMinimumGroupSize(strategy_.MinimumGroupSize());
  if (meets_min_group_size &&
      !TRY(CandidateMerge::IsPatchTooSmall(*this, base_segment_index,
                                           base_segment_glyphs))) {
    // Patch is big enough and meets minimum group size, no merge is needed.
    return std::nullopt;
  }
  if (!meets_min_group_size) {
    VLOG(0) << "Segment " << base_segment_index
            << " is below minimum group size ("
            << base_segment.Definition().codepoints.size() << " < "
            << strategy_.MinimumGroupSize() << "). Merging...";
  }

  std::optional<InvalidationSet> modified = std::nullopt;
  if (context_->GetTargetMode() != config::UNICODE_RANGE) {
    // Under unicode range composite conditions get dropped, so no benefit
    // to trying to merge around them.
    modified = TRY(TryMergingACompositeCondition(base_segment_index));
    if (modified.has_value()) {
      // Return to the parent method so it can reanalyze and reform groups
      return *modified;
    }
  }

  modified = TRY(TryMergingABaseSegment(base_segment_index));
  if (modified.has_value()) {
    // Return to the parent method so it can reanalyze and reform groups
    return *modified;
  }

  VLOG(0) << "Unable to get segment " << base_segment_index
          << " above minimum size. Continuing to next segment.";
  return std::nullopt;
}

bool Merger::CanMergeAsBaseSegment(segment_index_t base_segment_index,
                                   segment_index_t candidate) const {
  if (context_->glyph_groupings.ExclusiveGlyphs(candidate).empty()) {
    return false;
  }

  const auto& segments = context_->SegmentationInfo().Segments();
  const auto& base_def = segments[base_segment_index].Definition();
  const auto& candidate_def = segments[candidate].Definition();
  bool base_codepoints_only =
      !base_def.codepoints.empty() && base_def.feature_tags.empty();
  bool base_features_only =
      base_def.codepoints.empty() && !base_def.feature_tags.empty();
  return !((base_codepoints_only && !candidate_def.feature_tags.empty()) ||
           (base_features_only && !candidate_def.codepoints.empty()));
}

template <typename Iterator>
Merger::InertProbe<Iterator> Merger::CollectInertProbe(
    segment_index_t base_segment_index, const SegmentSet& accepted_batch,
    const GlyphSet& accepted_glyphs,
    const ift::common::CodepointSet& accepted_codepoints, Iterator start_it,
    Iterator end_it, size_t max_to_add) const {
  const auto& segments = context_->SegmentationInfo().Segments();
  InertProbe<Iterator> probe{accepted_batch, accepted_glyphs,
                             accepted_codepoints, start_it, 0, false};
  while (probe.next_it != end_it && probe.added_count < max_to_add) {
    segment_index_t candidate = SegmentIndexOf(*probe.next_it);
    if (!CanMergeAsBaseSegment(base_segment_index, candidate)) {
      ++probe.next_it;
      continue;
    }
    if (!context_->InertSegments().contains(candidate)) {
      probe.hit_non_inert = true;
      break;
    }
    probe.batch.insert(candidate);
    probe.glyphs.union_set(
        context_->glyph_groupings.ExclusiveGlyphs(candidate));
    probe.codepoints.union_set(segments.at(candidate).Definition().codepoints);
    probe.added_count++;
    ++probe.next_it;
  }
  return probe;
}

template <typename Iterator>
StatusOr<SegmentSet> Merger::FindInertBatchToMerge(
    segment_index_t base_segment_index, const GlyphSet& base_glyphs,
    uint32_t base_patch_size, Iterator& next_segment_it, Iterator end_it) {
  uint32_t min_patch_size = strategy_.PatchSizeMinBytes();
  uint32_t max_patch_size = strategy_.PatchSizeMaxBytes();
  uint32_t min_group_size = strategy_.MinimumGroupSize();
  const auto& base_segment =
      context_->SegmentationInfo().Segments().at(base_segment_index);
  bool check_min_group_size = min_group_size > 1 &&
                              base_segment.Definition().feature_tags.empty() &&
                              base_segment.Definition().design_space.empty();

  SegmentSet accepted_batch;
  GlyphSet accepted_glyphs = base_glyphs;
  ift::common::CodepointSet accepted_codepoints =
      base_segment.Definition().codepoints;
  uint32_t accepted_size = base_patch_size;
  size_t step = 1;
  bool searching_boundary = false;

  while (next_segment_it != end_it) {
    if (static_cast<uint64_t>(accepted_size) + BEST_CASE_MERGE_SIZE_DELTA >
        max_patch_size) {
      break;
    }

    InertProbe<Iterator> probe = CollectInertProbe(
        base_segment_index, accepted_batch, accepted_glyphs,
        accepted_codepoints, next_segment_it, end_it, step);
    if (probe.added_count == 0) {
      next_segment_it = probe.next_it;
      break;
    }

    uint32_t trial_size =
        (min_patch_size == 0 && max_patch_size == UINT32_MAX)
            ? 0
            : TRY(context_->patch_size_cache->GetPatchSize(probe.glyphs));
    bool below_min_target =
        trial_size < min_patch_size ||
        (check_min_group_size && probe.codepoints.size() < min_group_size);
    if (below_min_target && trial_size <= max_patch_size) {
      // Still below min_patch_size or min_group_size: commit this probe and
      // keep growing.
      accepted_batch = std::move(probe.batch);
      accepted_glyphs = std::move(probe.glyphs);
      accepted_codepoints = std::move(probe.codepoints);
      accepted_size = trial_size;
      next_segment_it = probe.next_it;
      if (probe.hit_non_inert || next_segment_it == end_it) {
        break;
      }
      step = searching_boundary ? std::max<size_t>(1, step / 2) : step * 2;
    } else if (probe.added_count > 1) {
      // Crossed min_patch_size / min_group_size (or max_patch_size) within a
      // multi-segment probe: binary-search with a smaller step from the same
      // position.
      searching_boundary = true;
      step = probe.added_count / 2;
    } else if (trial_size <= max_patch_size) {
      // Single segment reached both min_patch_size and min_group_size within
      // max_patch_size: commit and finish.
      accepted_batch = std::move(probe.batch);
      next_segment_it = probe.next_it;
      break;
    } else {
      // Single inert segment exceeds max_patch_size: skip it and continue.
      next_segment_it = probe.next_it;
      searching_boundary = false;
      step = 1;
    }
  }

  return accepted_batch;
}

template <typename Iterator>
StatusOr<std::optional<InvalidationSet>> Merger::TryMergingABaseSegmentFrom(
    segment_index_t base_segment_index, Iterator next_segment_it,
    Iterator end_it) {
  const GlyphSet& base_glyphs =
      context_->glyph_groupings.ExclusiveGlyphs(base_segment_index);
  if (base_glyphs.empty()) {
    return std::nullopt;
  }

  uint32_t base_patch_size =
      TRY(context_->patch_size_cache->GetPatchSize(base_glyphs));
  if (static_cast<uint64_t>(base_patch_size) + BEST_CASE_MERGE_SIZE_DELTA >
      strategy_.PatchSizeMaxBytes()) {
    return std::nullopt;
  }

  if (next_segment_it != end_it &&
      SegmentIndexOf(*next_segment_it) == base_segment_index) {
    ++next_segment_it;
  }

  while (next_segment_it != end_it) {
    segment_index_t s = SegmentIndexOf(*next_segment_it);
    if (!CanMergeAsBaseSegment(base_segment_index, s)) {
      ++next_segment_it;
      continue;
    }

    SegmentSet segments_to_merge;
    if (context_->InertSegments().contains(s)) {
      segments_to_merge = TRY(FindInertBatchToMerge(
          base_segment_index, base_glyphs, base_patch_size, next_segment_it,
          end_it));
      if (segments_to_merge.empty()) {
        continue;
      }
    } else {
      segments_to_merge = {s};
      ++next_segment_it;
    }

    auto modified = TRY(TryMerge(base_segment_index, segments_to_merge));
    if (modified.has_value()) {
      VLOG(0) << "  Merging segments from base patch into segment "
              << base_segment_index << ": " << segments_to_merge.ToString();
      return modified;
    }
  }

  return std::nullopt;
}

StatusOr<std::optional<InvalidationSet>> Merger::TryMergingABaseSegment(
    segment_index_t base_segment_index) {
  if (!codepoint_ordered_segments_.empty()) {
    const auto& base_segment =
        context_->SegmentationInfo().Segments().at(base_segment_index);
    auto start_it = codepoint_ordered_segments_.lower_bound(
        CodepointOrderedSegment(base_segment, base_segment_index));
    return TryMergingABaseSegmentFrom(base_segment_index, start_it,
                                      codepoint_ordered_segments_.end());
  }
  auto start_it = candidate_segments_.lower_bound(base_segment_index);
  return TryMergingABaseSegmentFrom(base_segment_index, start_it,
                                    candidate_segments_.end());
}

StatusOr<std::optional<InvalidationSet>> Merger::TryMergingACompositeCondition(
    segment_index_t base_segment_index) {
  const auto& segments = context_->SegmentationInfo().Segments();
  const auto& base_def = segments.at(base_segment_index).Definition();
  bool base_is_codepoint_only =
      !base_def.codepoints.empty() && base_def.feature_tags.empty();

  // Map from candidate triggering segment set to whether merging those segments
  // collapses at least one composite condition into the unitary patch.
  flat_hash_map<SegmentSet, bool> candidate_merges;
  for (const ActivationCondition* next_condition :
       context_->glyph_groupings.TriggeringSegmentToConditions(
           base_segment_index)) {
    if (next_condition->IsUnitary()) {
      // Unitary conditions only reference a single segment so there is nothing
      // to merge.
      continue;
    }

    SegmentSet triggering_segments = next_condition->TriggeringSegments();
    if (base_is_codepoint_only) {
      // Merge assessment does not allow mixing features and codepoints,
      // so if the base has only codepoints then only merge the codepoint
      // segments from the condition.
      SegmentSet feature_only;
      for (segment_index_t s : triggering_segments) {
        const auto& def = segments.at(s).Definition();
        if (def.codepoints.empty() && !def.feature_tags.empty()) {
          feature_only.insert(s);
        }
      }
      triggering_segments.subtract(feature_only);
    }

    if (triggering_segments.size() <= 1 ||
        !triggering_segments.contains(base_segment_index) ||
        !triggering_segments.is_subset_of(candidate_segments_) ||
        MixesExclusiveAndNonExclusiveSegments(triggering_segments)) {
      continue;
    }

    bool is_unitary_after_merge =
        next_condition->ReplaceSegments(base_segment_index, triggering_segments)
            .IsUnitary();
    candidate_merges[std::move(triggering_segments)] |= is_unitary_after_merge;
  }

  // For ordering candidates we first prefer merges that result in an exclusive patch.
  // Then we prefer smaller merges (in terms of number of segments), finally
  // order by the segment set contents. The first candidate merge which satisfies
  // the max patch size criteria is selected.
  std::vector<std::pair<SegmentSet, bool>> ordered_candidates(
      candidate_merges.begin(), candidate_merges.end());
  std::sort(ordered_candidates.begin(), ordered_candidates.end(),
            [](const auto& a, const auto& b) {
              if (a.second != b.second) {
                return a.second > b.second;
              }
              if (a.first.size() != b.first.size()) {
                return a.first.size() < b.first.size();
              }
              return a.first < b.first;
            });

  for (const auto& [triggering_segments, _] : ordered_candidates) {
    auto modified = TRY(TryMerge(base_segment_index, triggering_segments));
    if (!modified.has_value()) {
      continue;
    }

    VLOG(0) << "  Merging segments from composite patch into segment "
            << base_segment_index << ": " << triggering_segments.ToString();
    return modified;
  }

  return std::nullopt;
}

StatusOr<std::optional<InvalidationSet>> Merger::TryMerge(
    segment_index_t base_segment_index, const SegmentSet& to_merge_segments_) {
  // TODO(garretrieger): extensions/improvements that could be made:
  // - Can we reduce # of closures for the additional conditions checks?
  //   - is the full analysis needed to get the or set?
  // - Use merging and/or duplication to ensure minimum patch size.
  //   - composite patches (NOT STARTED)
  // - Multi segment combination testing with GSUB dep analysis to guide.

  // Attempt to merge to_merge_semgents into base_segment_index. If maximum
  // patch size would be exceeded does not merge and returns nullopt.
  //
  // Otherwise the segment definitions are merged and any affected downstream
  // info (glyph conditions and glyph groupings) are invalidated. The set of
  // invalidated glyph ids is returned.
  auto maybe_candidate_merge = TRY(CandidateMerge::AssessSegmentMerge(
      *this, base_segment_index, to_merge_segments_, std::nullopt));
  if (!maybe_candidate_merge.has_value()) {
    return std::nullopt;
  }
  auto& candidate_merge = maybe_candidate_merge.value();
  return candidate_merge.Apply(*this);
}

SegmentSet Merger::CutoffSegments() const {
  SegmentSet result;

  unsigned num_segments = context_->SegmentationInfo().Segments().size();
  segment_index_t start = optimization_cutoff_segment_;
  if (!num_segments || start > num_segments - 1) {
    return result;
  }

  result.insert_range(start, num_segments - 1);
  result.intersect(inscope_segments_);
  return result;
}

Status Merger::ApplyInitFontMove(const GlyphSet& glyphs_to_move, double delta) {
  VLOG(0) << "  Moving " << glyphs_to_move.size()
          << " glyphs into the initial font (cost delta = " << delta << ")";

  TRYV(Context().MoveGlyphsToInitFont(glyphs_to_move));
  TRYV(ReassignInitSubset());

  return absl::OkStatus();
}

void Merger::LogMergedSizeHistogram() const {
  if (!ShouldRecordMergedSizeReductions()) {
    return;
  }

  std::stringstream histogram_string;
  histogram_string << "reduction_percent, count" << std::endl;
  for (const auto [percent, count] : merged_size_reduction_histogram_) {
    histogram_string << percent << ", " << count << std::endl;
  }
  VLOG(0) << "Merged Size Reduction Histogram for "
          << strategy_.Name().value_or("unamed") << std::endl
          << histogram_string.str();
}

}  // namespace ift::encoder