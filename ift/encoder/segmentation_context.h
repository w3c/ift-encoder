#ifndef IFT_ENCODER_SEGMENTATION_CONTEXT_H_
#define IFT_ENCODER_SEGMENTATION_CONTEXT_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "hb.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/config/segmenter_config.pb.h"
#include "ift/encoder/dependency_closure.h"
#include "ift/encoder/estimated_patch_size_cache.h"
#include "ift/encoder/glyph_closure_cache.h"
#include "ift/encoder/glyph_condition_set.h"
#include "ift/encoder/glyph_groupings.h"
#include "ift/encoder/glyph_segmentation.h"
#include "ift/encoder/invalidation_set.h"
#include "ift/encoder/patch_size_cache.h"
#include "ift/encoder/requested_segmentation_information.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/encoder/woff2_patch_size_cache.h"
#include "ift/freq/probability_calculator.h"

namespace ift::encoder {

// Stores all of the information used during generating of a glyph segmentation.
//
// The following high level information is stored:
// 1. requested segmentation: the input segmentation in terms of codepoints.
// 2. glyph closure cache: helper for computing glyph closures that caches the
// results.
// 3. glyph condition set: per glyph what conditions activate that glyph.
// 4. glyph groupings: glyphs grouped by activation conditions.
//
// Information flows through these items:
// 1. Generated from the input.
// 3. Generated based on #1.
// 4. Generated based on #1 and #3.
//
// These pieces all support incremental update. For example if 1. is updated we
// can incrementally update the down stream items 3. and 4. Only needing to
// recompute the parts that change as a result of the changes in 1.
class SegmentationContext {
 public:
  SegmentationContext(const SegmentationContext&) = delete;
  SegmentationContext& operator=(const SegmentationContext&) = delete;
  SegmentationContext(SegmentationContext&&) = delete;
  SegmentationContext& operator=(SegmentationContext&&) = delete;

  static absl::StatusOr<std::shared_ptr<SegmentationContext>> Create(
      hb_face_t* face, const SubsetDefinition& initial_segment,
      const std::vector<Segment>& segments,
      ift::config::ConditionAnalysisMode condition_analysis_mode,
      uint32_t brotli_quality, uint32_t init_font_brotli_quality,
      std::shared_ptr<ift::common::DataFileResolver> resolver,
      ift::config::TargetMode target_mode = ift::config::IFT,
      bool include_empty_glyphs = false) {
    // TODO(garretrieger): argument list is getting long, switch to a builder
    // pattern for construction.

    std::unique_ptr<GlyphClosureCache> closure_cache =
        TRY(GlyphClosureCache::Create(face, *resolver));
    std::unique_ptr<RequestedSegmentationInformation> segmentation_info =
        TRY(RequestedSegmentationInformation::Create(segments, initial_segment,
                                                     *closure_cache));

    bool exclude_empty_glyphs =
        (target_mode != config::UNICODE_RANGE) && !include_empty_glyphs;
    std::shared_ptr<SegmentationContext> context(new SegmentationContext(
        face, condition_analysis_mode, brotli_quality, init_font_brotli_quality,
        std::move(closure_cache), std::move(segmentation_info),
        std::move(resolver), target_mode, exclude_empty_glyphs));

    TRYV(context->InitPatchSizeCaches());
    TRYV(context->InitDependencyClosure());
    return context;
  }

  /*
   * Generates a segmentation context for the provided segmentation input.
   *
   * This context will contain the initial groupings without doing any merging.
   * Useful for writing tests that require a initialized segmentation context.
   */
  static absl::StatusOr<std::shared_ptr<SegmentationContext>>
  InitializeSegmentationContext(
      hb_face_t* face, SubsetDefinition initial_segment,
      std::vector<Segment> segments,
      ift::config::ConditionAnalysisMode condition_analysis_mode,
      uint32_t brotli_quality, uint32_t init_font_brotli_quality,
      std::shared_ptr<ift::common::DataFileResolver> resolver,
      ift::config::TargetMode target_mode = ift::config::IFT,
      bool include_empty_glyphs = false);

 private:
  SegmentationContext(
      hb_face_t* face,
      ift::config::ConditionAnalysisMode condition_analysis_mode,
      uint32_t brotli_quality, uint32_t init_font_brotli_quality,
      std::unique_ptr<GlyphClosureCache> closure_cache,
      std::unique_ptr<RequestedSegmentationInformation> segmentation_info,
      std::shared_ptr<ift::common::DataFileResolver> resolver,
      ift::config::TargetMode target_mode, bool exclude_empty_glyphs)
      : glyph_closure_cache(std::move(closure_cache)),
        original_face(ift::common::make_hb_face(hb_face_reference(face))),
        segmentation_info_(std::move(segmentation_info)),
        dependency_closure_(nullptr),
        glyph_condition_set(hb_face_get_glyph_count(face)),
        glyph_groupings(hb_face_get_glyph_count(face),
                        condition_analysis_mode ==
                            config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION),
        brotli_quality_(brotli_quality),
        init_font_brotli_quality_(init_font_brotli_quality),
        condition_analysis_mode_(condition_analysis_mode),
        target_mode_(target_mode),
        exclude_empty_glyphs_(exclude_empty_glyphs),
        resolver_(std::move(resolver)) {}

  absl::Status InitPatchSizeCaches() {
    patch_size_cache =
        TRY(NewPatchSizeCache(original_face.get(), brotli_quality_));
    patch_size_cache_for_init_font =
        TRY(NewPatchSizeCache(original_face.get(), init_font_brotli_quality_));
    return absl::OkStatus();
  }

  absl::Status InitDependencyClosure() {
    dependency_closure_ = TRY(DependencyClosure::Create(
        segmentation_info_.get(), original_face.get(), *resolver_));
    return absl::OkStatus();
  }

 public:
  unsigned BrotliQuality() const { return brotli_quality_; }

  ift::config::TargetMode GetTargetMode() const { return target_mode_; }

  // Convert the information in this context into a finalized GlyphSegmentation
  // representation.
  absl::StatusOr<GlyphSegmentation> ToGlyphSegmentation() const {
    GlyphSegmentation segmentation = TRY(glyph_groupings.ToGlyphSegmentation(
        *segmentation_info_, target_mode_ == config::UNICODE_RANGE));
    TRYV(ValidateSegmentation(segmentation));
    return segmentation;
  }

  // Caches the initial segmentation probabilities per glyph based on the
  // initial segment definitions and activation conditions.
  absl::Status CacheInitialGlyphProbabilities(
      absl::Span<const std::shared_ptr<const freq::ProbabilityCalculator>>
          probability_calculators);

  const absl::flat_hash_map<glyph_id_t, double>& InitialGlyphProbabilities()
      const {
    return initial_glyph_probabilities_;
  }

  // Returns the multi-segment interaction conditions, interacting segment sets,
  // and their associated glyphs. When dependency_closure_ is present, includes
  // segments that interact with a glyph even if dropped from its
  // ActivationCondition by simplification; otherwise falls back to
  // non-exclusive conditions in glyph_groupings.
  absl::btree_map<std::pair<ActivationCondition, common::SegmentSet>,
                  common::GlyphSet>
  InteractingSegmentsAndGlyphs() const;

  void LogClosureStatistics() const {
    uint64_t total_closures =
        glyph_closure_cache->CacheHits() + glyph_closure_cache->CacheMisses();

    double hb_subset_rate =
        total_closures == 0
            ? 0.0
            : 100.0 * ((double)glyph_closure_cache->CacheMisses() /
                       (double)total_closures);
    double cache_hit_rate =
        total_closures == 0
            ? 0.0
            : 100.0 * ((double)glyph_closure_cache->CacheHits() /
                       (double)total_closures);

    VLOG(0) << ">> Of " << total_closures << " closure operations:" << std::endl
            << "  " << glyph_closure_cache->CacheMisses() << " ("
            << hb_subset_rate << "%) were handled by hb-subset-plan"
            << std::endl
            << "  " << glyph_closure_cache->CacheHits() << " ("
            << cache_hit_rate << "%) were provided by the cache" << std::endl;
  }

  const ift::common::SegmentSet& InertSegments() const {
    return inert_segments_;
  }

  const RequestedSegmentationInformation& SegmentationInfo() const {
    return *segmentation_info_;
  }

  ift::config::ConditionAnalysisMode GetConditionAnalysisMode() const {
    return condition_analysis_mode_;
  }

  // Assign a new merged segment to base and clear all of the segments that
  // were merged into it.
  uint32_t AssignMergedSegment(segment_index_t base,
                               const ift::common::SegmentSet& to_merge,
                               const Segment& merged_segment, bool is_inert) {
    unsigned count =
        segmentation_info_->AssignMergedSegment(base, to_merge, merged_segment);
    inert_segments_.subtract(to_merge);
    if (is_inert) {
      inert_segments_.insert(base);
    } else {
      inert_segments_.erase(base);
    }
    return count;
  }

  /*
   * Removes all condition and grouping information related to all gids in
   * glyphs.
   */
  absl::Status InvalidateGlyphInformationForMerge(
      const ift::common::GlyphSet& glyphs,
      const ift::common::SegmentSet& segments, segment_index_t base_segment) {
    if (!dependency_closure_) {
      return absl::FailedPreconditionError(
          "DependencyClosure has been released.");
    }
    // TODO(garretrieger): now that invalidation here is only for glyph
    // condition set we should consider changing this so that invalidation is
    // internal to glyph condition set reprocessing (like with GroupGlyphs).
    //
    // Note: glyph_groupings will be automatically invalidated as needed when
    // group glyphs is called.
    glyph_condition_set.InvalidateGlyphInformation(glyphs, segments);

    return dependency_closure_->SegmentsMerged(base_segment, segments);
  }

  // Signals no more changes will be made to init font.
  //
  // Allows cached data related to handling init font updates to be released.
  void InitFontMergingDone() {
    if (dependency_closure_ && SegmentationInfo().SegmentsAreDisjoint()) {
      dependency_closure_->ReleaseInitFontCaches();
    }
  }

  // Signals no more merges will be performed.
  //
  // Allows cached data related to handling merges to be released.
  void MergingDone() {
    patch_size_cache.reset();
    patch_size_cache_for_init_font.reset();
    dependency_closure_.reset();
  }

  // Checks that the incrementally generated glyph conditions and groupings in
  // this context match what would be produced non-incrementally from scratch.
  absl::Status ValidateIncrementalGroupings();

  // Moves `glyphs` into the initial font without closure expansion or
  // updating DependencyClosure, and removes them from `glyph_condition_set`
  // and `glyph_groupings`.
  absl::Status MoveGlyphsToInitFont(const ift::common::GlyphSet& glyphs);

  // Unions `def` into the effective initial font segment without closure
  // expansion or removing items from `Segments()`.
  void AddToInitFontSegment(const SubsetDefinition& def) {
    segmentation_info_->AddToInitFontSegment(def);
  }

  // Promotes segments from `eligible_segments` into the initial font's
  // table-keyed sets when they appear in at least one moved initial-font glyph
  // condition and have no remaining patch satisfied by that segment alone.
  // Clears any segment whose definition is now contained in the initial font
  // and no longer triggers any remaining patches.
  absl::Status PromoteInitFontSegments(
      const ift::common::SegmentSet& eligible_segments);

  // Clears segments in `unused_segments` from `SegmentationInfo()` and
  // `inert_segments_`, and updates `dependency_closure_` to reflect their
  // inclusion in the unsegmented initial font.
  absl::Status ClearUnusedInitSegments(
      const ift::common::SegmentSet& unused_segments) {
    if (unused_segments.empty()) {
      return absl::OkStatus();
    }
    segmentation_info_->ClearUnusedInitSegments(unused_segments);
    inert_segments_.subtract(unused_segments);
    if (dependency_closure_ != nullptr) {
      TRYV(dependency_closure_->SegmentsClearedToInitFont(unused_segments));
    }
    return absl::OkStatus();
  }

  /*
   * Replaces the segment list, invalidates all condition and grouping
   * information, and fully reprocesses all segments.
   */
  absl::Status ResetSegments(std::vector<Segment> segments);

  // Regenerates glyphs conditions and groupings for the set of things specified
  // in invalidation.
  //
  // Note: InvalidateGlyphInformationForMerge must be called first to clear out
  // any old information.
  absl::Status ReprocessChanged(InvalidationSet modified);

  // Regenerates glyphs conditions and groupings for all segments.
  absl::Status ReprocessAll();

  // Excludes empty outline glyphs from InitFontMoveTargetGlyphs() in IFT mode
  // and removes any remaining non-init empty glyphs from glyph_condition_set
  // and glyph_groupings.
  absl::Status ExcludeEmptyGlyphs();

 private:
  const ift::common::GlyphSet& TargetGlyphs() const {
    // In unicode range mode we generate fonts from the
    // glyph sets, so all glyphs whether they have empty
    // glyph outlines are not, are relevant.
    //
    // In IFT mode the end output is glyph outline patches
    // which only affect outine tables (gvar/glyf/CFF/CFF2).
    // So glyphs whose outline data is empty don't need to
    // be patched and thus don't need to be targets in the
    // segmentation analysis.
    //
    // In both cases init font glyphs are excluded since these
    // are assumed to be always present.
    return (target_mode_ == config::UNICODE_RANGE)
               ? segmentation_info_->NonInitFontGlyphs()
               : segmentation_info_->NonInitFontNonEmptyGlyphs();
  }

  static const ift::common::GlyphSet& InitFontMoveTargetGlyphsFor(
      const RequestedSegmentationInformation& info,
      ift::config::TargetMode target_mode, bool exclude_empty_glyphs) {
    if (!exclude_empty_glyphs || target_mode == config::UNICODE_RANGE) {
      return info.NonInitFontGlyphs();
    }
    return info.NonInitFontNonEmptyGlyphs();
  }

  const ift::common::GlyphSet& InitFontMoveTargetGlyphs() const {
    // During the initial font move phase (!exclude_empty_glyphs_), empty
    // outline glyphs are included so high-probability empty-glyph codepoints
    // (such as space) can be evaluated and moved into the initial font.
    return InitFontMoveTargetGlyphsFor(*segmentation_info_, target_mode_,
                                       exclude_empty_glyphs_);
  }

  // Update the glyph groups for 'glyphs'.
  //
  // The glyph condition set must be up to date and fully computed prior to
  // calling this.
  absl::Status GroupGlyphs(const ift::common::GlyphSet& glyphs,
                           const ift::common::SegmentSet& modified_segments) {
    return glyph_groupings.GroupGlyphs(*segmentation_info_, glyph_condition_set,
                                       glyphs, modified_segments);
  }

  void TransferDependencyGraphGlyphConditions(const common::GlyphSet& gids);

  bool IsSegmentInert(segment_index_t s) const;
  void RefreshInertSegments();

  /*
   * Ensures that the produce segmentation is:
   * - Disjoint (no duplicated glyphs) and doesn't overlap what's in the initial
   * font.
   * - Fully covers the full closure.
   */
  absl::Status ValidateSegmentation(
      const GlyphSegmentation& segmentation) const;

  void LogUnreachableGlyphs(
      const ift::common::GlyphSet& unreachable_glyphs) const;

  void LogSegmentCodepointCountHistogram(
      const GlyphSegmentation& segmentation) const;

  // If the merging strategy specifies a minimum cost threshold, this computes
  // the segment where we should stop computing optimized merges. This is
  // considered to be the place where the potentional upside of optimization is
  // too small to be worthwhile.
  absl::StatusOr<segment_index_t> ComputeSegmentCutoff() const;

  absl::Status RefreshUnicodeRangePatchSizeCaches() {
    if (target_mode_ == config::UNICODE_RANGE) {
      estimated_compression_ratio_ = std::nullopt;
      estimated_woff2_base_overhead_ = std::nullopt;
      patch_size_cache =
          TRY(NewPatchSizeCache(original_face.get(), brotli_quality_));
      patch_size_cache_for_init_font = TRY(
          NewPatchSizeCache(original_face.get(), init_font_brotli_quality_));
    }
    return absl::OkStatus();
  }

  absl::StatusOr<std::unique_ptr<PatchSizeCache>> NewPatchSizeCache(
      hb_face_t* face, uint32_t brotli_quality) {
    if (target_mode_ == config::UNICODE_RANGE) {
      SubsetDefinition base_subset = segmentation_info_->InitFontSegment();
      base_subset.gids.union_set(segmentation_info_->InitFontGlyphs());
      if (brotli_quality == 0) {
        if (!estimated_compression_ratio_.has_value() ||
            !estimated_woff2_base_overhead_.has_value()) {
          auto params = EstimatedWoff2PatchSizeCache::EstimateParameters(
              face, base_subset);
          if (params.ok()) {
            estimated_woff2_base_overhead_ = params->first;
            estimated_compression_ratio_ = params->second;
          }
        }
        if (estimated_compression_ratio_.has_value() &&
            estimated_woff2_base_overhead_.has_value()) {
          return EstimatedWoff2PatchSizeCache::New(
              face, *estimated_woff2_base_overhead_,
              *estimated_compression_ratio_);
        }
      }
      return std::unique_ptr<PatchSizeCache>(new Woff2PatchSizeCache(
          face, std::move(base_subset), brotli_quality));
    }

    if (brotli_quality == 0) {
      if (!estimated_compression_ratio_.has_value()) {
        auto r = EstimatedPatchSizeCache::EstimateCompressionRatio(face);
        if (r.ok()) {
          estimated_compression_ratio_ = *r;
        }
      }

      if (estimated_compression_ratio_.has_value()) {
        return EstimatedPatchSizeCache::New(face,
                                            *estimated_compression_ratio_);
      }
    }
    return std::unique_ptr<PatchSizeCache>(
        new PatchSizeCacheImpl(face, brotli_quality));
  }

 private:
  std::optional<double> estimated_compression_ratio_;
  std::optional<uint32_t> estimated_woff2_base_overhead_;

 public:
  // Caches and logging
  std::unique_ptr<PatchSizeCache> patch_size_cache;
  std::unique_ptr<PatchSizeCache> patch_size_cache_for_init_font;
  std::unique_ptr<GlyphClosureCache> glyph_closure_cache;

  // Init
  ift::common::hb_face_unique_ptr original_face;

 private:
  std::unique_ptr<RequestedSegmentationInformation> segmentation_info_;
  std::unique_ptr<DependencyClosure> dependency_closure_;

 public:
  // == Phase 1 - derived from segments and init information
  GlyphConditionSet glyph_condition_set;

  // == Phase 2 - derived from glyph_condition_set and init information.
  GlyphGroupings glyph_groupings;

 private:
  // == Merging Segment metadata
  // segments that don't interact with anything
  ift::common::SegmentSet inert_segments_;

  unsigned brotli_quality_;
  unsigned init_font_brotli_quality_;

  ift::config::ConditionAnalysisMode condition_analysis_mode_;
  ift::config::TargetMode target_mode_;
  bool exclude_empty_glyphs_;
  std::shared_ptr<ift::common::DataFileResolver> resolver_;

  absl::flat_hash_map<glyph_id_t, double> initial_glyph_probabilities_;
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_SEGMENTATION_CONTEXT_H_