#include "ift/encoder/segmentation_context.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/dependency_closure.h"
#include "ift/encoder/glyph_condition_set.h"
#include "ift/encoder/glyph_segmentation.h"
#include "ift/encoder/init_subset_defaults.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"

using ift::config::ConditionAnalysisMode;
using ift::config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION;

using absl::btree_map;
using absl::Status;
using absl::StatusOr;
using ift::common::DataFileResolver;
using ift::common::GlyphSet;
using ift::common::IntSet;
using ift::common::SegmentSet;

namespace ift::encoder {

namespace {

void PrintCondition(const GlyphGroupings& groupings,
                    const ActivationCondition& condition, bool added) {
  const auto& glyphs = groupings.ConditionsAndGlyphs().at(condition);
  VLOG(0) << (added ? "++ " : "-- ") << condition.ToString() << " => "
          << glyphs.ToString();
}

void PrintDiff(const GlyphGroupings& a, const GlyphGroupings& b) {
  auto it_a = a.OrderedConditions().begin();
  auto it_b = b.OrderedConditions().begin();

  while (it_a != a.OrderedConditions().end() ||
         it_b != b.OrderedConditions().end()) {
    if (it_a == a.OrderedConditions().end()) {
      PrintCondition(b, **it_b, true);
      it_b++;
    } else if (it_b == b.OrderedConditions().end()) {
      PrintCondition(a, **it_a, false);
      it_a++;
    } else if (**it_a == **it_b) {
      if (a.ConditionsAndGlyphs().at(**it_a) !=
          b.ConditionsAndGlyphs().at(**it_b)) {
        PrintCondition(a, **it_a, false);
        PrintCondition(b, **it_b, true);
      }
      it_a++;
      it_b++;
    } else if (**it_a < **it_b) {
      PrintCondition(a, **it_a, false);
      it_a++;
    } else {
      PrintCondition(b, **it_b, true);
      it_b++;
    }
  }
}

void PopulateGlyphConditionSet(
    const absl::flat_hash_map<glyph_id_t, ActivationCondition>& conditions,
    const GlyphSet& gids, ConditionAnalysisMode condition_analysis_mode,
    GlyphConditionSet& out) {
  for (glyph_id_t g : gids) {
    ActivationCondition condition = conditions.at(g);
    if (condition.IsUnitary()) {
      condition = ActivationCondition::exclusive_segment(
          *condition.TriggeringSegments().begin(), 0);
    } else if (condition_analysis_mode == DEP_GRAPH_ONLY_WITH_SIMPLIFICATION &&
               !condition.IsPurelyConjunctive() &&
               !condition.IsPurelyDisjunctive()) {
      // In DEP_GRAPH_ONLY_WITH_SIMPLIFICATION mode mixed conditions are
      // simplified into a disjunctive superset.
      // TODO(garretrieger): it may be better to do this conversion during dep
      // graph construction, since it could in some cases reduce the cost of dep
      // graph construction significantly.
      condition = condition.NonCompositeSuperset();
    }
    out.SetCondition(g, condition);
  }
}

}  // namespace

Status SegmentationContext::ValidateIncrementalGroupings() {
  if (!glyph_closure_cache) {
    return absl::FailedPreconditionError("GlyphClosureCache is null.");
  }

  std::unique_ptr<RequestedSegmentationInformation> segmentation_info =
      TRY(RequestedSegmentationInformation::Create(
          SegmentationInfo().Segments().CopySegments(),
          SegmentationInfo().InitFontSegment(), *glyph_closure_cache));

  std::unique_ptr<DependencyClosure> dep_closure =
      TRY(DependencyClosure::CreateImmutable(segmentation_info.get(),
                                             original_face.get(), *resolver_));

  const GlyphSet& target_gids = InitFontMoveTargetGlyphsFor(
      *segmentation_info, target_mode_, exclude_empty_glyphs_);
  uint32_t glyph_count = hb_face_get_glyph_count(original_face.get());

  GlyphConditionSet non_incremental_condition_set(glyph_count);
  PopulateGlyphConditionSet(dep_closure->AllGlyphConditions(), target_gids,
                            condition_analysis_mode_,
                            non_incremental_condition_set);
  // Release dep_closure before constructing GlyphGroupings to limit peak RAM.
  dep_closure.reset();

  GlyphGroupings non_incremental_groupings(
      glyph_count,
      condition_analysis_mode_ == config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION);
  for (const GlyphSet& group :
       TRY(glyph_groupings.CombinedPatches().NonIdentityGroups())) {
    TRYV(non_incremental_groupings.CombinePatches(group, {}));
  }
  TRYV(non_incremental_groupings.GroupGlyphs(
      *segmentation_info, non_incremental_condition_set, target_gids, {}));

  if (non_incremental_groupings.ConditionsAndGlyphs() !=
      glyph_groupings.ConditionsAndGlyphs()) {
    VLOG(0) << "-- incremental grouping";
    VLOG(0) << "++ non-incremental grouping";
    PrintDiff(glyph_groupings, non_incremental_groupings);
    return absl::FailedPreconditionError(
        "conditions_and_glyphs aren't correct.");
  }

  if (non_incremental_condition_set != glyph_condition_set) {
    return absl::FailedPreconditionError("glyph_condition_set isn't correct.");
  }

  if (non_incremental_groupings != glyph_groupings) {
    return absl::FailedPreconditionError("glyph groups aren't correct.");
  }

  return absl::OkStatus();
}

Status SegmentationContext::CacheInitialGlyphProbabilities(
    absl::Span<const std::shared_ptr<const freq::ProbabilityCalculator>>
        probability_calculators) {
  initial_glyph_probabilities_.clear();
  std::vector<std::unique_ptr<freq::SegmentProbabilityCalculator>>
      bound_calculators;
  bound_calculators.reserve(probability_calculators.size());
  auto segments = segmentation_info_->SharedSegments();
  for (const auto& calculator : probability_calculators) {
    bound_calculators.push_back(
        TRY(freq::ProbabilityCalculator::BindToSegments(calculator, segments)));
  }

  for (const auto& [cond, gids] : glyph_groupings.ConditionsAndGlyphs()) {
    double max_prob = 0.0;
    for (const auto& calculator : bound_calculators) {
      double prob = TRY(cond.Probability(*calculator));
      if (prob > max_prob) {
        max_prob = prob;
      }
    }
    for (glyph_id_t gid : gids) {
      initial_glyph_probabilities_[gid] = max_prob;
    }
  }
  return absl::OkStatus();
}

btree_map<std::pair<ActivationCondition, SegmentSet>, GlyphSet>
SegmentationContext::InteractingSegmentsAndGlyphs() const {
  btree_map<std::pair<ActivationCondition, SegmentSet>, GlyphSet> result;

  const auto& interacting_map =
      dependency_closure_->AllGlyphInteractingSegments();
  for (const auto& [condition, glyphs] :
       glyph_groupings.ConditionsAndGlyphs()) {
    for (glyph_id_t gid : glyphs) {
      auto it = interacting_map.find(gid);
      if (it != interacting_map.end() && it->second.size() > 1) {
        result[{condition, it->second}].insert(gid);
      }
    }
  }
  return result;
}

Status SegmentationContext::ValidateSegmentation(
    const GlyphSegmentation& segmentation) const {
  GlyphSet visited;
  const auto& initial_closure = segmentation.InitialFontGlyphClosure();
  auto check_disjoint = [&](const GlyphSet& gids) -> Status {
    for (glyph_id_t gid : gids) {
      if (initial_closure.contains(gid)) {
        return absl::FailedPreconditionError(absl::StrCat(
            "Initial font glyph g", gid, " is present in a patch."));
      }
      if (visited.contains(gid)) {
        return absl::FailedPreconditionError(
            "Glyph segments are not disjoint.");
      }
      visited.insert(gid);
    }
    return absl::OkStatus();
  };

  for (const auto& [id, gids] : segmentation.GidSegments()) {
    TRYV(check_disjoint(gids));
  }

  if (target_mode_ == config::UNICODE_RANGE) {
    for (const auto& condition : segmentation.Conditions()) {
      if (!condition.IsExclusive()) {
        return absl::FailedPreconditionError(absl::StrCat(
            "Non-exclusive condition found in UNICODE_RANGE mode: ",
            condition.ToString()));
      }
    }

    // In unicode range mode not all conditions get record into segmentation, so
    // check disjointness across the non-exclusive patches which were skipped.
    GlyphSet unreachable_glyphs;
    for (const ActivationCondition* cond :
         glyph_groupings.OrderedConditions()) {
      if (cond->IsExclusive()) {
        continue;
      }
      const GlyphSet& gids = glyph_groupings.ConditionsAndGlyphs().at(*cond);
      TRYV(check_disjoint(gids));
      unreachable_glyphs.union_set(gids);
    }

    LogUnreachableGlyphs(unreachable_glyphs);
    LogSegmentCodepointCountHistogram(segmentation);
  }

  GlyphSet full_minus_initial = segmentation_info_->FullClosure();
  full_minus_initial.subtract(initial_closure);

  const GlyphSet& required_glyphs = TargetGlyphs();

  if (!required_glyphs.is_subset_of(visited)) {
    GlyphSet missing = required_glyphs;
    missing.subtract(visited);
    return absl::FailedPreconditionError(
        "Not all glyphs in the full closure have been placed. Missing: " +
        missing.ToString());
  }
  if (!visited.is_subset_of(full_minus_initial)) {
    GlyphSet extra = visited;
    extra.subtract(full_minus_initial);
    return absl::FailedPreconditionError(
        "Unexpected glyphs outside the full closure have been placed: " +
        extra.ToString());
  }

  for (const auto& condition : segmentation.Conditions()) {
    auto it = segmentation.GidSegments().find(condition.activated());
    if (it == segmentation.GidSegments().end()) {
      return absl::FailedPreconditionError(absl::StrCat(
          "Patch ", condition.activated(), " does not have glyphs specified"));
    }

    const auto& glyphs = it->second;
    for (const auto& sub_group : condition.conditions()) {
      if (TRY(glyph_closure_cache->HasAdditionalConditions(
              &SegmentationInfo(), sub_group, glyphs))) {
        return absl::FailedPreconditionError(absl::StrCat(
            "Found a condition which does not satisfy the glyph closure "
            "requirement: ",
            condition.ToString(), " ", glyphs.ToString(), ", sub group ",
            sub_group.ToString(), " failed the check."));
      }
    }
  }

  return absl::OkStatus();
}

void SegmentationContext::LogUnreachableGlyphs(
    const GlyphSet& unreachable_glyphs) const {
  std::vector<std::pair<glyph_id_t, double>> ordered_glyphs;
  ordered_glyphs.reserve(unreachable_glyphs.size());
  for (glyph_id_t gid : unreachable_glyphs) {
    double initial_prob = 0.0;
    if (auto it = initial_glyph_probabilities_.find(gid);
        it != initial_glyph_probabilities_.end()) {
      initial_prob = it->second;
    }
    ordered_glyphs.emplace_back(gid, initial_prob);
  }

  std::sort(ordered_glyphs.begin(), ordered_glyphs.end(),
            [](const auto& a, const auto& b) {
              if (a.second != b.second) {
                return a.second > b.second;
              }
              return a.first < b.first;
            });

  auto gid_to_unicode = common::FontHelper::GidToUnicodeMap(original_face.get());
  for (const auto& [gid, initial_prob] : ordered_glyphs) {
    std::string cp_str;
    auto cp_it = gid_to_unicode.find(gid);
    if (cp_it != gid_to_unicode.end() && !cp_it->second.empty()) {
      if (cp_it->second.size() == 1) {
        cp_str = absl::StrFormat("U+%X, ", *cp_it->second.min());
      } else {
        std::vector<std::string> hex_cps;
        for (uint32_t cp : cp_it->second) {
          hex_cps.push_back(absl::StrFormat("U+%X", cp));
        }
        cp_str =
            absl::StrCat("{", absl::StrJoin(hex_cps, ", "), "}, ");
      }
    }

    std::string gid_str = absl::StrFormat("g%u, ", gid);
    std::string prob_str = absl::StrFormat("%.3g%%", initial_prob * 100.0);
    VLOG(0) << absl::StrFormat("Unreachable glyph %-8s%-10sP = %-9s",
                               gid_str, cp_str, prob_str);
  }
  VLOG(0) << "Total unreachable glyphs: " << unreachable_glyphs.size();
}

void SegmentationContext::LogSegmentCodepointCountHistogram(
    const GlyphSegmentation& segmentation) const {
  absl::btree_map<size_t, uint32_t> codepoint_count_histogram;
  for (const auto& segment : segmentation.Segments()) {
    if (segment.codepoints.empty()) {
      continue;
    }
    codepoint_count_histogram[segment.codepoints.size()]++;
  }

  std::stringstream histogram_string;
  histogram_string << "codepoint_count, segment_count" << std::endl;
  for (const auto& [codepoint_count, segment_count] :
       codepoint_count_histogram) {
    histogram_string << codepoint_count << ", " << segment_count << std::endl;
  }
  VLOG(0) << "Segment Codepoint Count Histogram:" << std::endl
          << histogram_string.str();
}

Status SegmentationContext::ReprocessChanged(InvalidationSet modified) {
  if (!dependency_closure_) {
    return absl::FailedPreconditionError(
        "DependencyClosure has been released.");
  }
  GlyphSet affected =
      dependency_closure_->SegmentsToAffectedGlyphs({modified.base_segment});
  affected.intersect(TargetGlyphs());
  modified.glyphs.union_set(affected);
  TransferDependencyGraphGlyphConditions(modified.glyphs);

  return GroupGlyphs(modified.glyphs, modified.segments);
}

Status SegmentationContext::ReprocessAll() {
  if (!dependency_closure_) {
    return absl::FailedPreconditionError(
        "DependencyClosure has been released.");
  }
  // Pull conditions directly out of the dep graph instead of running closure
  // processing.
  TransferDependencyGraphGlyphConditions(InitFontMoveTargetGlyphs());

  return GroupGlyphs(InitFontMoveTargetGlyphs(), {});
}

Status SegmentationContext::ExcludeEmptyGlyphs() {
  if (target_mode_ == config::UNICODE_RANGE || exclude_empty_glyphs_) {
    return absl::OkStatus();
  }

  GlyphSet empty_gids = InitFontMoveTargetGlyphs();
  empty_gids.subtract(TargetGlyphs());
  exclude_empty_glyphs_ = true;
  if (empty_gids.empty()) {
    return absl::OkStatus();
  }

  glyph_condition_set.InvalidateGlyphInformation(empty_gids);
  return GroupGlyphs(empty_gids, {});
}

/*
 * Invalidates all grouping information and fully reprocesses all segments.
 */
Status SegmentationContext::ReassignInitSubset(SubsetDefinition new_def) {
  if (!dependency_closure_) {
    return absl::FailedPreconditionError(
        "DependencyClosure has been released.");
  }
  GlyphConditionSet previous_glyph_condition_set = glyph_condition_set;
  GlyphSet total_removed_gids;
  SegmentSet total_segments_with_changed_defs;
  SegmentSet total_segments_to_reprocess;

  while (true) {
    // Figure out what's going to change before making the change so that we
    // can utilize the dep graph to locate affected segments.
    new_def = TRY(glyph_closure_cache->ExpandClosure(new_def));
    GlyphSet removed_gids = InitFontMoveTargetGlyphs();
    removed_gids.intersect(new_def.gids);
    total_removed_gids.union_set(removed_gids);

    SegmentSet segments_with_changed_defs;
    uint32_t s_index = 0;
    for (const auto& s : segmentation_info_->Segments()) {
      if (s.Definition().codepoints.intersects(new_def.codepoints)) {
        segments_with_changed_defs.insert(s_index);
      }
      for (hb_tag_t f : s.Definition().feature_tags) {
        if (new_def.feature_tags.contains(f)) {
          segments_with_changed_defs.insert(s_index);
          break;
        }
      }
      s_index++;
    }
    total_segments_with_changed_defs.union_set(segments_with_changed_defs);

    SubsetDefinition new_def_delta = new_def;
    new_def_delta.Subtract(SegmentationInfo().InitFontSegment());
    SegmentSet segments_to_reprocess =
        TRY(dependency_closure_->SegmentsThatInteractWith(new_def_delta));
    total_segments_to_reprocess.union_set(segments_to_reprocess);

    TRYV(segmentation_info_->ReassignInitSubset(*glyph_closure_cache, new_def));
    // Dep closure doesn't need the expanded affected set, as it will traverse
    // from the input segments to find the affected subgraph.
    TRYV(dependency_closure_->InitFontChanged(segments_with_changed_defs));

    GlyphSet always_true_glyphs = dependency_closure_->AlwaysTrueGlyphs();
    always_true_glyphs.intersect(TargetGlyphs());
    if (always_true_glyphs.empty()) {
      break;
    }

    VLOG(0) << "Moving " << always_true_glyphs.size()
            << " always-true glyphs into the initial font.";
    new_def = SegmentationInfo().InitFontSegment();
    new_def.gids.union_set(always_true_glyphs);
  }

  if (target_mode_ == config::UNICODE_RANGE) {
    estimated_compression_ratio_ = std::nullopt;
    estimated_woff2_base_overhead_ = std::nullopt;
    TRYV(InitPatchSizeCaches());
  }

  // All segments depend on the init subset def, so we must reprocess
  // everything. First reset condition set information:
  glyph_condition_set.InvalidateGlyphInformation(total_removed_gids);
  glyph_condition_set.InvalidateGlyphInformation(total_segments_to_reprocess);
  inert_segments_.subtract(total_segments_to_reprocess);

  // Then reprocess segments:
  GlyphSet gids;
  for (segment_index_t s : total_segments_to_reprocess) {
    gids.union_set(dependency_closure_->SegmentsToAffectedGlyphs({s}));
  }
  gids.intersect(InitFontMoveTargetGlyphs());
  TransferDependencyGraphGlyphConditions(gids);

  // the groupings can be incrementally recomputed by looking at what conditions
  // have changed.
  GlyphSet changed_gids = std::move(total_removed_gids);
  for (glyph_id_t gid : InitFontMoveTargetGlyphs()) {
    const auto& new_conditions = glyph_condition_set.ConditionsFor(gid);
    if (previous_glyph_condition_set.ConditionsFor(gid) != new_conditions) {
      changed_gids.insert(gid);
    }
  }

  TRYV(GroupGlyphs(changed_gids, total_segments_with_changed_defs));

  return absl::OkStatus();
}

Status SegmentationContext::ResetSegments(std::vector<Segment> segments) {
  if (!dependency_closure_) {
    return absl::FailedPreconditionError(
        "DependencyClosure has been released.");
  }
  segmentation_info_->ResetSegments(std::move(segments));
  TRYV(dependency_closure_->SegmentsReset());
  uint32_t glyph_count = hb_face_get_glyph_count(original_face.get());
  glyph_condition_set = GlyphConditionSet(glyph_count);
  glyph_groupings = GlyphGroupings(
      glyph_count,
      condition_analysis_mode_ == config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION);
  inert_segments_.clear();
  return ReprocessAll();
}

StatusOr<std::shared_ptr<SegmentationContext>>
SegmentationContext::InitializeSegmentationContext(
    hb_face_t* face, SubsetDefinition initial_segment,
    std::vector<Segment> segments,
    ConditionAnalysisMode condition_analysis_mode, uint32_t brotli_quality,
    uint32_t init_font_brotli_quality,
    std::shared_ptr<DataFileResolver> resolver,
    ift::config::TargetMode target_mode, bool include_empty_glyphs) {
  if (!hb_face_get_glyph_count(face)) {
    return absl::InvalidArgumentError("Provided font has no glyphs.");
  }

  // The IFT compiler has a set of defaults always included in the initial font
  // add them here so we correctly factor them into the generated segmentation.
  AddInitSubsetDefaults(initial_segment);

  // No merging is done during init.
  std::shared_ptr<SegmentationContext> context =
      TRY(SegmentationContext::Create(
          face, initial_segment, segments, condition_analysis_mode,
          brotli_quality, init_font_brotli_quality, std::move(resolver),
          target_mode, include_empty_glyphs));

  // ### Generate the initial conditions and groupings by processing all
  // segments and glyphs. ###
  VLOG(0) << "Forming initial segmentation plan.";
  TRYV(context->ReprocessAll());
  GlyphSet always_true_glyphs =
      context->dependency_closure_->AlwaysTrueGlyphs();
  always_true_glyphs.intersect(context->TargetGlyphs());
  if (!always_true_glyphs.empty()) {
    VLOG(0) << "Moving " << always_true_glyphs.size()
            << " always-true glyphs into the initial font.";
    SubsetDefinition new_def = context->SegmentationInfo().InitFontSegment();
    new_def.gids.union_set(always_true_glyphs);
    TRYV(context->ReassignInitSubset(std::move(new_def)));
  }

  return context;
}

void SegmentationContext::TransferDependencyGraphGlyphConditions(
    const GlyphSet& gids) {
  PopulateGlyphConditionSet(dependency_closure_->AllGlyphConditions(), gids,
                            condition_analysis_mode_, glyph_condition_set);
  inert_segments_ = dependency_closure_->InertSegments();
}

}  // namespace ift::encoder