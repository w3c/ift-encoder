#ifndef IFT_ENCODER_CANDIDATE_MERGE_H_
#define IFT_ENCODER_CANDIDATE_MERGE_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "ift/common/int_set.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/invalidation_set.h"
#include "ift/encoder/requested_segmentation_information.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"

namespace ift::encoder {

class Merger;
class CandidateMergeTest;

struct CandidateMerge {
  friend class CandidateMergeTest;

 private:
  // The segment into which other segments will be merged. Only set for
  // segment merges (when merged_segment_ is present).
  std::optional<segment_index_t> base_segment_index_;

  // The set of segments to be merged into the base_segment_index.
  ift::common::SegmentSet segments_to_merge_;

  // The conditions of the patch to be merged into the base segment patch.
  // Only used for patch merges (when merged_segment_ is not present).
  std::optional<std::pair<ActivationCondition, ActivationCondition>>
      patch_merge_target_conditions_;
  std::optional<common::GlyphSet> patch_merge_glyphs_;

  // The result of merge the above segments. If it's not present then
  // that implies this merge is only a merge of the base segment patch
  // and the disjunctive patch with the condition segments_to_merge_.
  std::optional<Segment> merged_segment_;

  // If true the all of the segments participating in this merge are inert.
  bool input_segments_are_inert_;

  bool is_baseline_ = false;

  // Estimated size of the patch after merging.
  uint32_t new_patch_size_;

  // The estimated change overall cost of the segmentation if this merge
  // were to be appiled.
  double cost_delta_;

  // The set of glyphs that would be invalidated (need reprocessing) if this
  // merge is applied.
  ift::common::GlyphSet invalidated_glyphs_;

  CandidateMerge(Segment merged_segment) : merged_segment_(merged_segment) {}
  CandidateMerge() : merged_segment_(std::nullopt) {}

 public:
  static CandidateMerge BaselineCandidate(uint32_t base_segment_index,
                                          double cost_delta) {
    CandidateMerge merge(Segment({}));
    merge.base_segment_index_ = base_segment_index;
    merge.segments_to_merge_ = {base_segment_index};
    merge.input_segments_are_inert_ = true;
    merge.is_baseline_ = true;
    merge.new_patch_size_ = 0;
    merge.cost_delta_ = cost_delta;
    merge.invalidated_glyphs_ = {};
    return merge;
  }

  static CandidateMerge PatchMergeBaselineCandidate(double cost_delta) {
    CandidateMerge merge;
    merge.input_segments_are_inert_ = false;
    merge.is_baseline_ = true;
    merge.new_patch_size_ = 0;
    merge.cost_delta_ = cost_delta;
    merge.invalidated_glyphs_ = {};
    return merge;
  }

  bool IsBaseline() const { return is_baseline_; }

  const ift::common::SegmentSet& SegmentsToMerge() const {
    return segments_to_merge_;
  }

  double CostDelta() const { return cost_delta_; }

  bool operator==(const CandidateMerge& other) const {
    // base segment and segments to merge uniquely identify a candidate
    // merge operation.
    return base_segment_index_ == other.base_segment_index_ &&
           segments_to_merge_ == other.segments_to_merge_ &&
           merged_segment_.has_value() == other.merged_segment_.has_value();
  }

  bool operator<(const CandidateMerge& other) const {
    if (cost_delta_ != other.cost_delta_) {
      return cost_delta_ < other.cost_delta_;
    }
    if (merged_segment_.has_value() != other.merged_segment_.has_value()) {
      // Preference segment merges over direct patch merging.
      return merged_segment_.has_value();
    }
    if (base_segment_index_ != other.base_segment_index_) {
      return base_segment_index_ < other.base_segment_index_;
    }
    return segments_to_merge_ < other.segments_to_merge_;
  }

  // Applies this merge operation to the given SegmentationContext.
  absl::StatusOr<InvalidationSet> Apply(Merger& context);

 private:
  absl::Status ApplyPatchMerge(Merger& context);

 public:
  // Assess the results of merge base_segment_index with segments_to_merge
  // to produce a new combined segment.
  //
  // If the merge is not better than best_merge_candidate or not possible
  // then nullopt will be returned.
  //
  // Returns a candidate merge object which stores information on the merge.
  static absl::StatusOr<std::optional<CandidateMerge>> AssessSegmentMerge(
      Merger& context, segment_index_t base_segment_index,
      const ift::common::SegmentSet& segments_to_merge_,
      const std::optional<CandidateMerge>& best_merge_candidate);

  // Assess the result of merging together exactly two patches:
  // 1. The exclusive patch for base_segment_index.
  // 2. The patch associated with target_condition.
  //
  // If the merge is not better than best_merge_candidate or not possible
  // then nullopt will be returned.
  //
  // Returns a candidate merge object which stores information on the merge.
  static absl::StatusOr<std::optional<CandidateMerge>> AssessPatchMerge(
      Merger& context, const ActivationCondition& condition_a,
      const ActivationCondition& condition_b,
      const std::optional<CandidateMerge>& best_merge_candidate);

  // Computes the estimated size of the patch for a segment and returns true if
  // it is below the minimum.
  static absl::StatusOr<bool> IsPatchTooSmall(
      Merger& context, segment_index_t base_segment_index,
      const ift::common::GlyphSet& glyphs);

  // Computes the predicted change to the total cost if merged_segments
  // are joined together into a new segment.
  //
  // If best_case is true then this will compute an estimated best possible cost
  // delta from the merge (computationally cheap) instead of the real delta.
  //
  // If delta_to_beat is provided and the cost delta is guaranteed to exceed
  // delta_to_beat, computation will stop early and return CancelledError.
  template <bool best_case>
  static absl::StatusOr<double> ComputeCostDelta(
      Merger& merger, const ift::common::SegmentSet& merged_segments,
      std::optional<double> delta_to_beat);

  // Computes the predicted change to the total cost if `glyphs` (under
  // `condition`) are moved from their patch into the initial font.
  static absl::StatusOr<double> ComputeInitFontCostDelta(
      Merger& merger, uint32_t existing_init_font_size,
      const ActivationCondition& condition, const ift::common::GlyphSet& glyphs,
      absl::flat_hash_map<ift::common::GlyphSet, uint32_t>&
          smallest_size_increases,
      size_t profile_index = 0);

  // Overload using precomputed `patch_probability` and `patch_size`, tracking
  // the minimum observed init-font size increase in `smallest_size_increase`
  // (initialized to `UINT32_MAX` by the caller).
  static absl::StatusOr<double> ComputeInitFontCostDelta(
      Merger& merger, uint32_t existing_init_font_size,
      const ActivationCondition& condition, const ift::common::GlyphSet& glyphs,
      double patch_probability, uint32_t patch_size,
      uint32_t& smallest_size_increase);

  static absl::StatusOr<double> ComputeBestCaseInitFontCostDelta(
      Merger& merger, const ActivationCondition& condition,
      const ift::common::GlyphSet& glyphs, size_t profile_index = 0);

  static double ComputeBestCaseInitFontCostDelta(const Merger& merger,
                                                 double patch_probability,
                                                 uint32_t patch_size);

  struct PatchMergeDetails {
    ActivationCondition condition_a;
    ActivationCondition condition_b;
    ActivationCondition merged_condition;

    common::GlyphSet glyphs_a;
    common::GlyphSet glyphs_b;
    common::GlyphSet glyphs_existing;
    common::GlyphSet glyphs_merged;

    template <bool best_case>
    absl::StatusOr<double> ComputePatchMergeCostDelta(
        const Merger& merger) const;
  };

  static absl::StatusOr<PatchMergeDetails> ComputePatchMergeDetails(
      const Merger& merger, const ActivationCondition& condition_a,
      const ActivationCondition& condition_b);

  static absl::StatusOr<uint32_t> Woff2SizeOf(hb_face_t* original_face,
                                              const SubsetDefinition& def,
                                              int quality);

  static bool WouldMixFeaturesAndCodepoints(
      const RequestedSegmentationInformation& segment_info,
      segment_index_t base_segment_index,
      const ift::common::SegmentSet& segments);
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_CANDIDATE_MERGE_H_