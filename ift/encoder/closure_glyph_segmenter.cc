#include "ift/encoder/closure_glyph_segmenter.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "ift/common/compat_id.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/hb_set_unique_ptr.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/common/woff2.h"
#include "ift/config/auto_segmenter_config.h"
#include "ift/config/common.pb.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/compiler.h"
#include "ift/encoder/glyph_groupings.h"
#include "ift/encoder/glyph_segmentation.h"
#include "ift/encoder/invalidation_set.h"
#include "ift/encoder/merge_strategy.h"
#include "ift/encoder/merger.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/segmentation_context.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/probability_calculator.h"

using ift::config::FROM_FREQ_DATA;
using ift::config::FROM_MERGE_GROUPS;
using ift::config::kDefaultNetworkCost;
using ift::config::SegmentationPlan;
using ift::config::SegmentsProto;
using ift::config::TableKeyedSegmentMode;

using absl::btree_map;
using absl::btree_set;
using absl::flat_hash_map;
using absl::flat_hash_set;
using absl::node_hash_map;
using absl::Span;
using absl::Status;
using absl::StatusOr;
using absl::StrCat;
using ift::common::CodepointSet;
using ift::common::CompatId;
using ift::common::FontData;
using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_face_unique_ptr;
using ift::common::hb_set_unique_ptr;
using ift::common::IntSet;
using ift::common::make_hb_face;
using ift::common::make_hb_set;
using ift::common::SegmentSet;
using ift::common::Woff2;
using ift::freq::ProbabilityBound;
using ift::freq::ProbabilityCalculator;

namespace ift::encoder {

// An indepth description of how this segmentation implementation works can
// be found in ../../docs/segmenter.md.

Status CheckForDisjointCodepoints(
    const std::vector<SubsetDefinition>& subset_definitions) {
  CodepointSet union_of_codepoints;
  for (const auto& def : subset_definitions) {
    if (def.codepoints.intersects(union_of_codepoints)) {
      return absl::InvalidArgumentError(
          "Input subset definitions must have disjoint codepoint sets when "
          "using cost-based merging.");
    }
    union_of_codepoints.union_set(def.codepoints);
  }
  return absl::OkStatus();
}

static void PrintCondition(const GlyphGroupings& groupings,
                           const ActivationCondition& condition, bool added) {
  const auto& glyphs = groupings.ConditionsAndGlyphs().at(condition);
  VLOG(0) << (added ? "++ " : "-- ") << condition.ToString() << " => "
          << glyphs.ToString();
}

static void PrintDiff(const GlyphGroupings& a, const GlyphGroupings& b) {
  auto it_a = a.OrderedConditions().begin();
  auto it_b = b.OrderedConditions().begin();

  while (it_a != a.OrderedConditions().end() ||
         it_b != b.OrderedConditions().end()) {
    if (it_a == a.OrderedConditions().end()) {
      PrintCondition(b, *it_b, true);
      it_b++;
    } else if (it_b == b.OrderedConditions().end()) {
      PrintCondition(a, *it_a, false);
      it_a++;
    } else if (*it_a == *it_b) {
      if (a.ConditionsAndGlyphs().at(*it_a) !=
          b.ConditionsAndGlyphs().at(*it_b)) {
        PrintCondition(a, *it_a, false);
        PrintCondition(b, *it_b, true);
      }
      it_a++;
      it_b++;
    } else if (*it_a < *it_b) {
      PrintCondition(a, *it_a, false);
      it_a++;
    } else {
      PrintCondition(b, *it_b, true);
      it_b++;
    }
  }
}

/*
 * Checks that the incrementally generated glyph conditions and groupings in
 * context match what would have been produced by a non incremental process.
 *
 * Returns OkStatus() if they match.
 */
Status ValidateIncrementalGroupings(hb_face_t* face,
                                    const SegmentationContext& context) {
  std::shared_ptr<SegmentationContext> non_incremental_context =
      TRY(context.WithSameSettings());

  // Compute the glyph groupings/conditions from scratch to compare against the
  // incrementall produced ones.

  // Transfer over information on combined patches
  for (const GlyphSet& group :
       TRY(context.glyph_groupings.CombinedPatches().NonIdentityGroups())) {
    TRYV(non_incremental_context->glyph_groupings.CombinePatches(group, {}));
  }
  TRYV(non_incremental_context->ReprocessAll());

  if (non_incremental_context->glyph_groupings.ConditionsAndGlyphs() !=
      context.glyph_groupings.ConditionsAndGlyphs()) {
    VLOG(0) << "-- incremental grouping";
    VLOG(0) << "++ non-incremental grouping";
    PrintDiff(context.glyph_groupings,
              non_incremental_context->glyph_groupings);
    return absl::FailedPreconditionError(
        "conditions_and_glyphs aren't correct.");
  }

  if (non_incremental_context->glyph_condition_set !=
      context.glyph_condition_set) {
    return absl::FailedPreconditionError("glyph_condition_set isn't correct.");
  }

  if (non_incremental_context->glyph_groupings != context.glyph_groupings) {
    return absl::FailedPreconditionError("glyph groups aren't correct.");
  }

  return absl::OkStatus();
}

static size_t ClassifySegments(
    const std::vector<SubsetDefinition>& subset_definitions,
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const btree_map<SegmentSet, SegmentSet>& with_shared, bool ignore_empty,
    SegmentSet& ungrouped_segments, SegmentSet& shared_segments) {
  std::vector<uint32_t> group_count(subset_definitions.size());
  for (const auto& [segments, strategy] : merge_groups) {
    const SegmentSet& group_segments =
        with_shared.contains(segments) ? with_shared.at(segments) : segments;
    for (unsigned s : group_segments) {
      if (ignore_empty && subset_definitions[s].Empty()) {
        continue;
      }
      group_count[s]++;
    }
  }

  size_t active_segments = 0;
  for (unsigned s = 0; s < subset_definitions.size(); s++) {
    if (ignore_empty && subset_definitions[s].Empty()) {
      continue;
    }
    active_segments++;
    if (group_count[s] == 0) {
      ungrouped_segments.insert(s);
    } else if (group_count[s] > 1) {
      shared_segments.insert(s);
    }
  }
  return active_segments;
}

// Computes a single representative probability for each segment which is used
// to order segments within their merge group.
//
// A strategy may have more than one probability calculator (one per frequency
// data set), in which case the average probability across that strategies
// calculators is used. Averaging (instead of summing) keeps the value in
// [0, 1] so that it remains comparable to the strategies pre closure
// probability threshold, and comparable to the values computed for other
// strategies which may have a different number of calculators.
//
// A segment can be present in more than one merge group (shared segments), for
// those the largest of the per strategy averages is used.
static StatusOr<std::vector<ProbabilityBound>> ComputeSegmentProbabilities(
    const std::vector<SubsetDefinition>& subset_definitions,
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const btree_map<SegmentSet, SegmentSet>& with_shared) {
  std::vector<ProbabilityBound> out(subset_definitions.size(),
                                    ProbabilityBound::Zero());

  for (const auto& [merge_group_segments, strategy] : merge_groups) {
    if (!strategy.UseCosts()) {
      continue;
    }

    const auto& profiles = strategy.ProbabilityProfiles();
    if (profiles.empty()) {
      continue;
    }

    const SegmentSet& in_merge_group =
        with_shared.contains(merge_group_segments)
            ? with_shared.at(merge_group_segments)
            : merge_group_segments;

    for (segment_index_t s : in_merge_group) {
      double min = 0.0;
      double max = 0.0;
      for (const auto& profile : profiles) {
        ProbabilityBound p = TRY(profile.Calculator())
                                 ->ComputeProbability(subset_definitions[s]);
        min += p.Min();
        max += p.Max();
      }

      ProbabilityBound average(min / profiles.size(), max / profiles.size());
      if (average.Value() > out[s].Value()) {
        out[s] = average;
      }
    }
  }
  return out;
}

struct SegmentOrdering {
  unsigned group_index;
  freq::ProbabilityBound probability;
  unsigned original_index;

  bool operator<(const SegmentOrdering& other) const {
    if (group_index != other.group_index) {
      // Group index ascending.
      return group_index < other.group_index;
    }

    if (probability.Value() != other.probability.Value()) {
      // Segment probability descending.
      return probability.Value() > other.probability.Value();
    }

    // Break ties with original segment index ascending.
    return original_index < other.original_index;
  }
};

static std::vector<Segment> PreGroupSegments(
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const std::vector<SegmentOrdering>& ordering,
    const std::vector<SubsetDefinition>& subset_definitions,
    bool pregroup_segments, std::vector<uint32_t>& segment_index_map) {
  segment_index_map.resize(subset_definitions.size());
  std::vector<Segment> segments;

  unsigned i = 0;
  unsigned last_group_index = 0;
  auto merge_group_it = merge_groups.begin();
  auto ordering_it = ordering.begin();

  while (ordering_it != ordering.end()) {
    const auto& o = *ordering_it;
    if (o.group_index != last_group_index &&
        merge_group_it != merge_groups.end()) {
      merge_group_it++;
    }

    const MergeStrategy* strategy = nullptr;
    if (merge_group_it != merge_groups.end()) {
      strategy = &(merge_group_it->second);
    }

    Segment segment = Segment{subset_definitions[o.original_index]};
    ordering_it++;

    if (!pregroup_segments && segment.Definition().Empty()) {
      continue;
    }

    // Don't pregroup feature segments, these generally have broad interactions
    // and pre-grouping them blindly can cause poor outcomes.
    bool is_feature_segment = !segment.Definition().feature_tags.empty();

    segment_index_map[o.original_index] = i;

    if (pregroup_segments && strategy != nullptr && !is_feature_segment &&
        strategy->PreClosureGroupSize() > 1 &&
        o.probability.Value() <= strategy->PreClosureProbabilityThreshold()) {
      uint32_t remaining = strategy->PreClosureGroupSize() - 1;
      while (remaining > 0) {
        if (ordering_it == ordering.end() ||
            ordering_it->group_index != o.group_index) {
          break;
        }

        // Don't pregroup feature segments, these generally have broad
        // interactions and pre-grouping them blindly can cause poor outcomes.
        if (!subset_definitions[ordering_it->original_index]
                 .feature_tags.empty()) {
          break;
        }

        segment.Definition().Union(
            subset_definitions[ordering_it->original_index]);
        segment_index_map[ordering_it->original_index] = i;

        ordering_it++;
        remaining--;
      }
    }

    last_group_index = o.group_index;
    segments.push_back(segment);
    i++;
  }

  return segments;
}

// Converts the input subset definitions to a sorted list of segments, remaps
// the merge_groups segment set keys to reflect the ordering changes.
static StatusOr<std::vector<Segment>> ToOrderedSegments(
    const std::vector<SubsetDefinition>& subset_definitions,
    btree_map<SegmentSet, MergeStrategy>& merge_groups,
    btree_map<SegmentSet, SegmentSet>& with_shared,
    bool pregroup_segments = true) {
  // This generates the following ordering:
  //
  // merge group 1 segments
  // ...
  // merge group n segments
  // shared segments
  // ungrouped segments
  //
  // Within a group segments are sorted by probability (determined by that
  // groups frequency data) descending (with original ordering breaking ties).
  // For merge groups that don't utilize cost, the original sorting order is
  // used.

  SegmentSet ungrouped_segments;
  SegmentSet shared_segments;
  size_t active_segments =
      ClassifySegments(subset_definitions, merge_groups, with_shared,
                       !pregroup_segments, ungrouped_segments, shared_segments);

  size_t grouped_codepoint_count = 0;
  size_t ungrouped_codepoint_count = 0;
  size_t shared_codepoint_count = 0;
  for (uint32_t s = 0; s < subset_definitions.size(); s++) {
    uint32_t count = subset_definitions.at(s).codepoints.size();
    if (ungrouped_segments.contains(s)) {
      ungrouped_codepoint_count += count;
    } else if (shared_segments.contains(s)) {
      shared_codepoint_count += count;
    } else {
      grouped_codepoint_count += count;
    }
  }


  VLOG(0) << "Segment classification: ";
  VLOG(0) << "  "
          << active_segments - ungrouped_segments.size() -
                 shared_segments.size()
          << " segments and " << grouped_codepoint_count << " codepoints in exactly one merge groups";
  VLOG(0) << "  " << shared_segments.size()
          << " segments and " << shared_codepoint_count << " codepoints that in two or more merge groups";
  VLOG(0) << "  " << ungrouped_segments.size() << " segments and " << ungrouped_codepoint_count << " codepoints that are ungrouped";

  std::vector<ProbabilityBound> segment_probabilities =
      TRY(ComputeSegmentProbabilities(subset_definitions, merge_groups, with_shared));

  std::vector<SegmentOrdering> ordering;
  uint32_t group_index = 0;
  for (const auto& [segments, strategy] : merge_groups) {
    for (uint32_t s : segments) {
      if (shared_segments.contains(s)) {
        // shared segments are placed separately
        continue;
      }

      ordering.push_back({
          .group_index = group_index,
          .probability = segment_probabilities[s],
          .original_index = s,
      });
    }

    group_index++;
  }

  for (segment_index_t s : shared_segments) {
    ordering.push_back({
        .group_index = group_index,
        .probability = segment_probabilities[s],
        .original_index = s,
    });
  }

  group_index++;
  for (segment_index_t s : ungrouped_segments) {
    ordering.push_back({
        .group_index = group_index,
        .probability = ProbabilityBound::Zero(),
        .original_index = s,
    });
  }

  std::sort(ordering.begin(), ordering.end());

  // maps from index in subset_definitions to the new ordering.
  std::vector<uint32_t> segment_index_map;
  std::vector<Segment> segment_defs =
      PreGroupSegments(merge_groups, ordering, subset_definitions,
                       pregroup_segments, segment_index_map);
  if (pregroup_segments) {
    VLOG(0) << "Segments pregrouped, " << segment_defs.size() << " remain:";
  }

  btree_map<SegmentSet, MergeStrategy> new_merge_groups;
  group_index = 0;
  btree_map<SegmentSet, SegmentSet> new_with_shared;
  for (auto& [segments, strategy] : merge_groups) {
    const SegmentSet& group_segments =
        with_shared.contains(segments) ? with_shared.at(segments) : segments;
    SegmentSet remapped;
    SegmentSet remapped_full;
    CodepointSet unique_codepoints;
    for (segment_index_t s : group_segments) {
      if (!pregroup_segments && subset_definitions[s].Empty()) {
        continue;
      }
      segment_index_t s_prime = segment_index_map[s];
      if (!shared_segments.contains(s)) {
        unique_codepoints.union_set(segment_defs.at(s_prime).Definition().codepoints);
        remapped.insert(s_prime);
      }
      remapped_full.insert(s_prime);
    }

    std::string name = std::to_string(group_index);
    if (strategy.Name().has_value()) {
      name = *strategy.Name();
    }

    VLOG(0) << "  Merge group " << name << " has " << remapped.size()
            << " segments and " << unique_codepoints.size() << " codepoints.";
    group_index++;

    if (!new_merge_groups.insert(std::make_pair(remapped, std::move(strategy)))
             .second) {
      return absl::InvalidArgumentError(
          "Duplicate merge groups are not allowed.");
    }
    new_with_shared[remapped] = remapped_full;
  }

  merge_groups = std::move(new_merge_groups);
  with_shared = std::move(new_with_shared);
  return segment_defs;
}

StatusOr<GlyphSegmentation> ClosureGlyphSegmenter::CodepointToGlyphSegments(
    hb_face_t* face, SubsetDefinition initial_segment,
    const std::vector<SubsetDefinition>& subset_definitions,
    std::optional<MergeStrategy> strategy) const {
  btree_map<SegmentSet, MergeStrategy> merge_groups;
  if (!subset_definitions.empty() && strategy.has_value()) {
    SegmentSet all;
    all.insert_range(0, subset_definitions.size() - 1);
    merge_groups = {{all, std::move(*strategy)}};
  }

  return CodepointToGlyphSegments(face, initial_segment, subset_definitions,
                                  merge_groups);
}

StatusOr<std::vector<Merger>> ToMergers(
    std::shared_ptr<SegmentationContext> context,
    const btree_map<SegmentSet, SegmentSet>& with_shared,
    btree_map<SegmentSet, MergeStrategy> merge_groups) {
  std::vector<Merger> mergers;
  for (auto& [segments, strategy] : merge_groups) {
    mergers.push_back(TRY(Merger::New(context, std::move(strategy), segments,
                                      with_shared.at(segments))));
  }
  return mergers;
}

static StatusOr<GlyphSegmentation> ToFinalSegmentation(
    SegmentationContext& context) {
  context.LogClosureStatistics();
  return context.ToGlyphSegmentation();
}

Status ClosureGlyphSegmenter::ValidateInput(
    const std::vector<SubsetDefinition>& subset_definitions,
    const btree_map<SegmentSet, MergeStrategy>& merge_groups) const {
  if (condition_analysis_mode_ != ift::config::DEP_GRAPH_ONLY &&
      condition_analysis_mode_ !=
          ift::config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION) {
    return absl::InvalidArgumentError(
        "Closure-based condition_analysis_mode values are deprecated and "
        "unsupported; use DEP_GRAPH_ONLY or "
        "DEP_GRAPH_ONLY_WITH_SIMPLIFICATION.");
  }

  if (disjoint_conditions_probability_threshold_ < 0.0 ||
      disjoint_conditions_probability_threshold_ > 1.0) {
    return absl::InvalidArgumentError(
        "disjoint_conditions_probability_threshold must be in [0.0, 1.0].");
  }

  if (target_mode_ == ift::config::UNICODE_RANGE) {
    for (const auto& def : subset_definitions) {
      if (!def.feature_tags.empty()) {
        return absl::InvalidArgumentError(
            "Input subset definitions must not contain layout features when "
            "target_mode is UNICODE_RANGE.");
      }
    }

    for (const auto& [segments, strategy] : merge_groups) {
      if (strategy.UseCosts() && strategy.HasInitFontMerge()) {
        return absl::InvalidArgumentError(
            "Initial font merging must not be enabled when target_mode is "
            "UNICODE_RANGE.");
      }
      if (strategy.UsePatchMerges()) {
        return absl::InvalidArgumentError(
            "Patch merging must be disabled when target_mode is "
            "UNICODE_RANGE.");
      }
    }
  }

  for (const auto& [segments, strategy] : merge_groups) {
    if (strategy.UseCosts()) {
      TRYV(CheckForDisjointCodepoints(subset_definitions));
      break;
    }
  }

  return absl::OkStatus();
}

static void LogMergeForDisjointConditions(
    const SegmentSet& to_merge,
    std::optional<double> condition_probability = std::nullopt) {
  if (condition_probability.has_value()) {
    VLOG(0) << "  Merging segments " << to_merge.size() << " segments "
            << "(probability = " << *condition_probability << ")";
  } else {
    VLOG(0) << "  Merging segments " << to_merge.size() << " segments";
  }
}

using BoundCalculatorList =
    std::vector<std::unique_ptr<ift::freq::SegmentProbabilityCalculator>>;

static StatusOr<bool> ShouldMergeForDisjointConditions(
    const ActivationCondition& condition, const SegmentSet& to_merge,
    double probability_threshold,
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const flat_hash_map<const MergeStrategy*, BoundCalculatorList>&
        strategy_calculators) {
  if (to_merge.size() <= 1) {
    return false;
  }
  if (merge_groups.empty()) {
    LogMergeForDisjointConditions(to_merge);
    return true;
  }

  const MergeStrategy* matching_strategy = nullptr;
  for (const auto& [merge_group_segments, strategy] : merge_groups) {
    if (to_merge.is_subset_of(merge_group_segments)) {
      matching_strategy = &strategy;
      break;
    }
  }
  if (matching_strategy == nullptr) {
    return false;
  }

  auto calc_it = strategy_calculators.find(matching_strategy);
  if (calc_it == strategy_calculators.end() || calc_it->second.empty()) {
    LogMergeForDisjointConditions(to_merge);
    return true;
  }

  double total_prob = 0.0;
  for (const auto& calculator : calc_it->second) {
    total_prob += TRY(condition.Probability(*calculator));
  }
  double avg_prob = total_prob / (double)calc_it->second.size();
  if (probability_threshold <= 0.0 || avg_prob > probability_threshold) {
    LogMergeForDisjointConditions(to_merge, avg_prob);
    return true;
  }
  return false;
}

static StatusOr<GlyphPartition> PartitionInteractingSegments(
    const SegmentationContext& context, double probability_threshold,
    const btree_map<SegmentSet, MergeStrategy>& merge_groups) {
  auto segment_list = context.SegmentationInfo().SharedSegments();
  flat_hash_map<const MergeStrategy*, BoundCalculatorList> strategy_calculators;
  for (const auto& [_, strategy] : merge_groups) {
    if (!strategy.UseCosts()) {
      continue;
    }
    auto& calcs = strategy_calculators[&strategy];
    calcs.reserve(strategy.ProbabilityProfiles().size());
    for (const auto& profile : strategy.ProbabilityProfiles()) {
      calcs.push_back(TRY(ProbabilityCalculator::BindToSegments(
          TRY(profile.Calculator()), segment_list)));
    }
  }

  size_t num_segments = segment_list->size();
  size_t skipped_conditions = 0;
  GlyphSet skipped_glyphs;
  GlyphPartition segment_partition(num_segments);
  for (const auto& [cond_and_segments, glyphs] :
       context.InteractingSegmentsAndGlyphs()) {
    const ActivationCondition& condition = cond_and_segments.first;
    const SegmentSet& segments = cond_and_segments.second;
    if (segments.size() <= 1) {
      continue;
    }

    if (TRY(segment_partition.InSameGroup(segments))) {
      // These segments are already planned to be merged.
      continue;
    }

    if (!TRY(ShouldMergeForDisjointConditions(
            condition, segments, probability_threshold, merge_groups,
            strategy_calculators))) {
      skipped_conditions++;
      skipped_glyphs.union_set(glyphs);
      continue;
    }

    TRYV(segment_partition.Union(segments));
  }

  VLOG(0) << "  Skipped merging for " << skipped_conditions
          << " conditions and " << skipped_glyphs.size() << " glyphs.";
  return segment_partition;
}

static Status MergeInteractingSegmentSet(
    SegmentationContext& context, const SegmentSet& interacting_segments,
    segment_index_t base_segment, const SubsetDefinition& merged_def) {
  SegmentSet to_merge = interacting_segments;
  to_merge.erase(base_segment);

  GlyphSet gid_conditions_to_update;
  for (segment_index_t s : to_merge) {
    gid_conditions_to_update.union_set(
        context.glyph_condition_set.GlyphsWithSegment(s));
  }

  Segment merged_segment{merged_def};
  context.AssignMergedSegment(base_segment, to_merge, merged_segment,
                              /*is_inert=*/false);
  TRYV(context.InvalidateGlyphInformationForMerge(
      gid_conditions_to_update, interacting_segments, base_segment));
  return context.ReprocessChanged(
      InvalidationSet(gid_conditions_to_update, to_merge, base_segment));
}

static Status MergeInteractingSegmentSets(
    SegmentationContext& context,
    Span<const GlyphSet> interacting_segment_sets) {
  for (const GlyphSet& raw_segment_set : interacting_segment_sets) {
    SegmentSet interacting_segments;
    interacting_segments.union_set(raw_segment_set);

    segment_index_t base_segment = *interacting_segments.min();
    SubsetDefinition merged_def;
    for (segment_index_t s : interacting_segments) {
      merged_def.Union(
          context.SegmentationInfo().Segments().at(s).Definition());
    }

    TRYV(MergeInteractingSegmentSet(context, interacting_segments, base_segment,
                                    merged_def));
  }

  return absl::OkStatus();
}

static Status MakeActivationConditionsDisjoint(
    SegmentationContext& context,
    double disjoint_conditions_probability_threshold,
    btree_map<SegmentSet, MergeStrategy>& merge_groups,
    btree_map<SegmentSet, SegmentSet>& with_shared) {

  VLOG(0) << "Making activation conditions disjoint for unicode range.";
  size_t num_segments = context.SegmentationInfo().Segments().size();
  if (num_segments <= 1) {
    return absl::OkStatus();
  }

  GlyphPartition segment_partition = TRY(PartitionInteractingSegments(
      context, disjoint_conditions_probability_threshold, merge_groups));
  auto interacting_segment_sets = TRY(segment_partition.NonIdentityGroups());
  if (!interacting_segment_sets.empty()) {
    TRYV(MergeInteractingSegmentSets(context, interacting_segment_sets));
    if (!merge_groups.empty()) {
      std::vector<Segment> ordered_segments = TRY(ToOrderedSegments(
          context.SegmentationInfo().SegmentSubsetDefinitions(), merge_groups,
          with_shared, /*pregroup_segments=*/false));
      TRYV(context.ResetSegments(std::move(ordered_segments)));
    }
  }

  return absl::OkStatus();
}

StatusOr<GlyphSegmentation> ClosureGlyphSegmenter::CodepointToGlyphSegments(
    hb_face_t* face, SubsetDefinition initial_segment,
    const std::vector<SubsetDefinition>& subset_definitions,
    btree_map<SegmentSet, MergeStrategy> merge_groups) const {
  TRYV(ValidateInput(subset_definitions, merge_groups));

  hb_face_unique_ptr normalized_face = TRY(FontHelper::Normalize(face));
  face = normalized_face.get();

  btree_map<SegmentSet, SegmentSet> with_shared;
  std::vector<Segment> segments =
      TRY(ToOrderedSegments(subset_definitions, merge_groups, with_shared));

  bool has_init_font_merge = false;
  if (target_mode_ != ift::config::UNICODE_RANGE) {
    for (const auto& [_, strategy] : merge_groups) {
      if (strategy.UseCosts() && strategy.HasInitFontMerge()) {
        has_init_font_merge = true;
        break;
      }
    }
  }

  // When initial font merging is enabled in IFT mode, keep empty outline glyphs
  // in InitFontMoveTargetGlyphs() during the initial font move phase so
  // high-probability empty-glyph codepoints (such as space) can still be
  // evaluated and moved into the initial font before the remaining empty glyphs
  // are excluded.
  std::shared_ptr<SegmentationContext> context =
      TRY(SegmentationContext::InitializeSegmentationContext(
          face, initial_segment, std::move(segments), condition_analysis_mode_,
          brotli_quality_, init_font_merging_brotli_quality_, resolver_,
          target_mode_, /*include_empty_glyphs=*/has_init_font_merge));

  if (target_mode_ == ift::config::UNICODE_RANGE) {
    std::vector<std::shared_ptr<const ProbabilityCalculator>> calculators;
    for (const auto& [_, strategy] : merge_groups) {
      if (!strategy.UseCosts()) {
        continue;
      }
      for (const auto& profile : strategy.ProbabilityProfiles()) {
        calculators.push_back(TRY(profile.Calculator()));
      }
    }
    // Initial glyph probabilities are used at the end of segmentation to
    // report probabilities of occurence for any broken glyphs.
    TRYV(context->CacheInitialGlyphProbabilities(calculators));

    TRYV(MakeActivationConditionsDisjoint(
        *context, disjoint_conditions_probability_threshold_, merge_groups,
        with_shared));
  }

  std::vector<Merger> mergers =
      TRY(ToMergers(context, with_shared, merge_groups));

  // ### First phase of merging is to check for any patches which should be
  // moved to the initial font (eg. cases where the probability of a patch is
  // ~1.0). Do this only for strategies that have opted in.
  bool init_font_changed = false;
  for (Merger& merger : mergers) {
    if (!merger.Strategy().UseCosts() ||
        !merger.Strategy().HasInitFontMerge()) {
      continue;
    }
    for (size_t p = 0; p < merger.Strategy().ProbabilityProfiles().size();
         ++p) {
      const auto& profile = merger.Strategy().ProbabilityProfiles()[p];
      if (profile.init_font_merge_threshold.has_value()) {
        init_font_changed = true;
        TRYV(merger.ReassignInitSubset());
        TRYV(merger.MoveSegmentsToInitFont(p));
      }
    }
  }

  if (has_init_font_merge) {
    TRYV(context->ExcludeEmptyGlyphs());
  }

  if (init_font_changed || has_init_font_merge) {
    for (Merger& merger : mergers) {
      // Any init font moves or empty-glyph exclusions above can cause segment
      // or exclusive patch changes that affect other mergers, recompute the
      // candidate segments and caches for all mergers.
      TRYV(merger.ReassignInitSubset());
    }
  }

  if (merge_groups.empty()) {
    // No merging will be needed so we're done.
    if (target_mode_ == ift::config::UNICODE_RANGE) {
      TRYV(ValidateIncrementalGroupings(face, *context));
    }
    return ToFinalSegmentation(*context);
  }

  // ### Iteratively merge segments and incrementally reprocess affected data.
  // See ../../docs/segmenter.md for more details on how merging works.
  size_t merger_index = 0;
  std::string merger_name = std::to_string(merger_index);
  if (mergers[merger_index].Strategy().Name().has_value()) {
    merger_name = *mergers[merger_index].Strategy().Name();
  }

  VLOG(0) << "Starting merge selection for merge group " << merger_name
          << std::endl
          << "  " << mergers[merger_index].NumInscopeSegments()
          << " inscope segments, " << mergers[merger_index].NumCutoffSegments()
          << " have optimization disabled.";

  while (true) {
    auto& merger = mergers[merger_index];
    auto maybe_modified = TRY(merger.TryNextMerge());

    if (!maybe_modified.has_value()) {
      merger_index++;

      if (merger_index < mergers.size()) {
        std::string merger_name = std::to_string(merger_index);
        if (mergers[merger_index].Strategy().Name().has_value()) {
          merger_name = *mergers[merger_index].Strategy().Name();
        }
        VLOG(0) << "Merge group finished, starting next group " << merger_name
                << std::endl
                << "  " << mergers[merger_index].NumInscopeSegments()
                << " inscope segments, "
                << mergers[merger_index].NumCutoffSegments()
                << " have optimization disabled.";
        continue;
      }

      VLOG(0) << "Last merge group finished. Producing final segmentation.";
      // Nothing was merged so we're done.
      TRYV(ValidateIncrementalGroupings(face, *context));
      VLOG(0) << "Brotli calls during init font processing:";
      context->patch_size_cache_for_init_font->LogBrotliCallCount();
      VLOG(0) << "Brotli calls during merging:";
      context->patch_size_cache->LogBrotliCallCount();

      for (const auto& merger : mergers) {
        merger.LogMergedSizeHistogram();
      }

      return ToFinalSegmentation(*context);
    }

    TRYV(context->ReprocessChanged(std::move(*maybe_modified)));
  }

  return absl::InternalError("unreachable");
}

StatusOr<std::vector<SegmentationCost>> ClosureGlyphSegmenter::TotalCosts(
    hb_face_t* original_face, const GlyphSegmentation& segmentation,
    Span<const std::shared_ptr<const ProbabilityCalculator>>
        probability_calculators) const {
  SubsetDefinition non_ift;
  non_ift.Union(segmentation.InitialFontSegment());

  for (const auto& def : segmentation.Segments()) {
    non_ift.Union(def);
  }

  double init_font_size = 0.0;
  if (target_mode_ != ift::config::UNICODE_RANGE) {
    if (!segmentation.GidSegments().empty() ||
        !segmentation.InitialFontGlyphClosure().empty()) {
      FontData init_data = TRY(Compiler::CutMixedModeInitSubset(
          original_face, segmentation.InitialFontSegment()));
      // Mixed-mode always uses WOFF2 glyf_transform (see Compiler::Compile).
      FontData woff2 =
          TRY(Woff2::EncodeWoff2(init_data.str(), /*glyf_transform=*/true, 11));
      init_font_size = static_cast<double>(woff2.size());
    } else {
      init_font_size = TRY(CandidateMerge::Woff2SizeOf(
          original_face, segmentation.InitialFontSegment(), 11));
    }
  }
  double non_ift_font_size =
      TRY(CandidateMerge::Woff2SizeOf(original_face, non_ift, 11));
  double incremental_size =
      non_ift_font_size / (double)non_ift.codepoints.size();
  double init_font_ideal_size =
      (target_mode_ == ift::config::UNICODE_RANGE)
          ? 0.0
          : incremental_size *
                segmentation.InitialFontSegment().codepoints.size();

  // Use highest quality so we get the true cost.
  std::unique_ptr<PatchSizeCache> patch_sizer;
  if (target_mode_ == ift::config::UNICODE_RANGE) {
    SubsetDefinition base_subset = segmentation.InitialFontSegment();
    base_subset.gids.union_set(segmentation.InitialFontGlyphClosure());
    patch_sizer = std::make_unique<Woff2PatchSizeCache>(
        original_face, std::move(base_subset), 11);
  } else {
    patch_sizer = std::make_unique<PatchSizeCacheImpl>(original_face, 11);
  }

  CodepointSet covered_codepoints;
  for (const auto& probability_calculator : probability_calculators) {
    if (!probability_calculator) {
      return absl::InvalidArgumentError(
          "probability_calculators must not contain null entries.");
    }
    covered_codepoints.union_set(probability_calculator->CoveredCodepoints());
  }

  SegmentSet covered_segments;
  for (segment_index_t s = 0; s < segmentation.Segments().size(); s++) {
    if (segmentation.Segments().at(s).codepoints.intersects(
            covered_codepoints)) {
      covered_segments.insert(s);
    }
  }

  double uncovered_patch_cost = 0;
  for (const auto& c : segmentation.Conditions()) {
    if (c.Intersects(covered_segments)) {
      continue;
    }
    const GlyphSet& gids = segmentation.GidSegments().at(c.activated());
    double patch_size = (double)TRY(patch_sizer->GetPatchSize(gids));
    uncovered_patch_cost += patch_size + kDefaultNetworkCost;
  }

  auto segments = SegmentList::FromDefinitions(segmentation.Segments());
  std::vector<SegmentationCost> out;
  for (const auto& probability_calculator : probability_calculators) {
    auto segment_calculator = TRY(ProbabilityCalculator::BindToSegments(
        probability_calculator, segments));

    // TODO(garretrieger): for the total cost we need to also add in the table
    // keyed patch costs
    //                     may want to use the IFT compiler to produce the
    //                     complete encoding then compute table keyed costs from
    //                     that (in conjunction) with probability calculations.
    double total_cost = 0;

    for (const auto& c : segmentation.Conditions()) {
      double Pc = TRY(c.Probability(*segment_calculator));
      const GlyphSet& gids = segmentation.GidSegments().at(c.activated());
      double patch_size = (double)TRY(patch_sizer->GetPatchSize(gids));
      total_cost += Pc * (patch_size + kDefaultNetworkCost);
    }

    double ideal_cost = 0.0;
    for (unsigned cp : non_ift.codepoints) {
      if (segmentation.InitialFontSegment().codepoints.contains(cp)) {
        continue;
      }
      double Pcp = probability_calculator->ComputeProbability(cp).Value();
      ideal_cost += Pcp * incremental_size;
    }

    out.push_back(SegmentationCost{
        .name = std::string(probability_calculator->Name()),
        .ift_init_cost = init_font_size,
        .ift_patch_cost = total_cost,
        .uncovered_ift_patch_cost = uncovered_patch_cost,
        .non_ift_total_cost = non_ift_font_size,
        .ideal_init_cost = init_font_ideal_size,
        .ideal_patch_cost = ideal_cost,
    });
  }
  return out;
}

static std::vector<SubsetDefinition> TableKeyedSegmentsFromMergeGroups(
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const std::vector<SubsetDefinition>& segments,
    const SubsetDefinition& init_segment,
    const SegmentSet& feature_only_segments) {
  SegmentSet uncovered_segments;
  if (!segments.empty()) {
    uncovered_segments.insert_range(0, segments.size() - 1);
  }
  uncovered_segments.subtract(feature_only_segments);

  std::vector<SubsetDefinition> table_keyed_segments;
  for (const auto& [segment_ids, _] : merge_groups) {
    uncovered_segments.subtract(segment_ids);
    SubsetDefinition new_segment;
    for (uint32_t s : segment_ids) {
      if (feature_only_segments.contains(s)) {
        // feature only segments are placed in their own dedicated group
        continue;
      }
      new_segment.Union(segments.at(s));
    }
    new_segment.Subtract(init_segment);

    if (new_segment.Empty()) {
      continue;
    }

    table_keyed_segments.push_back(new_segment);
  }

  if (!uncovered_segments.empty()) {
    SubsetDefinition new_segment;
    for (uint32_t s : uncovered_segments) {
      new_segment.Union(segments.at(s));
    }
    new_segment.Subtract(init_segment);
    table_keyed_segments.push_back(new_segment);
  }

  return table_keyed_segments;
}

static StatusOr<std::vector<SubsetDefinition>> TableKeyedSegmentsFromFreqData(
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const std::vector<SubsetDefinition>& segments,
    const SubsetDefinition& init_segment,
    const SegmentSet& feature_only_segments) {
  CodepointSet all_segment_codepoints;
  for (segment_index_t s = 0; s < segments.size(); s++) {
    if (feature_only_segments.contains(s)) {
      continue;
    }
    const auto& segment = segments.at(s);
    if (!segment.feature_tags.empty() && !segment.codepoints.empty()) {
      return absl::InvalidArgumentError(
          "Segments that mix features and codepoints are not supported in "
          "FROM_FREQ_DATA mode.");
    }
    all_segment_codepoints.union_set(segment.codepoints);
  }

  std::vector<SubsetDefinition> table_keyed_segments;
  CodepointSet uncovered_codepoints = all_segment_codepoints;
  for (const auto& [_, strategy] : merge_groups) {
    if (!strategy.UseCosts()) {
      continue;
    }
    for (const auto& profile : strategy.ProbabilityProfiles()) {
      auto calculator = TRY(profile.Calculator());
      CodepointSet covered = calculator->CoveredCodepoints();
      covered.intersect(all_segment_codepoints);
      uncovered_codepoints.subtract(covered);

      SubsetDefinition new_segment;
      new_segment.codepoints = std::move(covered);
      new_segment.Subtract(init_segment);
      if (new_segment.Empty()) {
        continue;
      }
      table_keyed_segments.push_back(std::move(new_segment));
    }
  }

  if (!uncovered_codepoints.empty()) {
    SubsetDefinition new_segment;
    new_segment.codepoints = std::move(uncovered_codepoints);
    new_segment.Subtract(init_segment);
    if (!new_segment.Empty()) {
      table_keyed_segments.push_back(std::move(new_segment));
    }
  }

  return table_keyed_segments;
}

Status ClosureGlyphSegmenter::AddTableKeyedSegments(
    SegmentationPlan& plan,
    const btree_map<SegmentSet, MergeStrategy>& merge_groups,
    const std::vector<SubsetDefinition>& segments,
    const SubsetDefinition& init_segment, TableKeyedSegmentMode mode) {
  if (mode == ift::config::NONE) {
    return absl::OkStatus();
  }

  SegmentSet feature_only_segments;
  for (segment_index_t s = 0; s < segments.size(); s++) {
    const auto& segment = segments.at(s);
    if (!segment.feature_tags.empty() && segment.codepoints.empty()) {
      feature_only_segments.insert(s);
    }
  }

  std::vector<SubsetDefinition> table_keyed_segments;
  if (mode == FROM_MERGE_GROUPS) {
    table_keyed_segments = TableKeyedSegmentsFromMergeGroups(
        merge_groups, segments, init_segment, feature_only_segments);
  } else if (mode == FROM_FREQ_DATA) {
    table_keyed_segments = TRY(TableKeyedSegmentsFromFreqData(
        merge_groups, segments, init_segment, feature_only_segments));
  } else {
    return absl::InvalidArgumentError("Unknown TableKeyedSegmentMode.");
  }

  if (!feature_only_segments.empty()) {
    SubsetDefinition new_segment;
    for (uint32_t s : feature_only_segments) {
      new_segment.Union(segments.at(s));
    }
    new_segment.Subtract(init_segment);
    table_keyed_segments.push_back(new_segment);
  }

  uint32_t max_id = 0;
  for (const auto& [id, _] : plan.segments()) {
    if (id > max_id) {
      max_id = id;
    }
  }

  uint32_t next_id = max_id + 1;
  auto* plan_segments = plan.mutable_segments();
  for (const SubsetDefinition& def : table_keyed_segments) {
    GlyphSegmentation::SubsetDefinitionToSegment(def,
                                                 (*plan_segments)[next_id]);
    SegmentsProto* segment_ids = plan.add_non_glyph_segments();
    segment_ids->add_values(next_id);
    next_id++;
  }

  return absl::OkStatus();
}

}  // namespace ift::encoder
