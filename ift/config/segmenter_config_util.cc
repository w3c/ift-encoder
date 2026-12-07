#include "ift/config/segmenter_config_util.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/config/load_codepoints.h"
#include "ift/encoder/closure_glyph_segmenter.h"
#include "ift/encoder/glyph_segmentation.h"
#include "ift/encoder/merge_strategy.h"
#include "ift/encoder/subset_definition.h"
#include "ift/feature_registry/feature_registry.h"
#include "ift/freq/unicode_frequencies.h"

using absl::btree_map;
using absl::btree_set;
using absl::flat_hash_map;
using absl::StatusOr;
using ift::common::CodepointSet;
using ift::common::FontHelper;
using ift::common::SegmentSet;
using ift::encoder::ClosureGlyphSegmenter;
using ift::encoder::GlyphSegmentation;
using ift::encoder::MergeStrategy;
using ift::encoder::SubsetDefinition;
using ift::feature_registry::DefaultFeatureTags;
using ift::freq::UnicodeFrequencies;

namespace ift::config {

// Loads unicode frequency data from either a dedicated frequency data file or
// from the codepoint and frequency entries if no data file is given.
StatusOr<UnicodeFrequencies> SegmenterConfigUtil::GetFrequencyData(
    const std::string& frequency_data_file_path, bool built_in,
    std::optional<CodepointSet> filter) {
  if (built_in) {
    std::string data_dir = TRY(resolver_->GetFrequencyDataDirectory());
    std::string path = absl::StrCat(data_dir, "/", frequency_data_file_path);
    return LoadFrequenciesFromRiegeli(path.c_str(), filter);
  }

  std::filesystem::path freq_path = frequency_data_file_path;
  std::filesystem::path resolved_path = freq_path;
  if (freq_path.is_relative()) {
    std::filesystem::path config_path = config_file_path_;
    resolved_path = config_path.parent_path() / freq_path;
  }

  return LoadFrequenciesFromRiegeli(resolved_path.c_str(), filter);
}

SubsetDefinition SegmenterConfigUtil::SegmentProtoToSubsetDefinition(
    const SegmentProto& segment) {
  SubsetDefinition def;
  def.codepoints.union_set(Values(segment.codepoints()));
  def.feature_tags = TagValues(segment.features());
  return def;
}

std::vector<SubsetDefinition> SegmenterConfigUtil::ConfigToSegments(
    const SegmenterConfig& config, const SubsetDefinition& init_segment,
    const CodepointSet& font_codepoints,
    const btree_set<hb_tag_t>& font_features,
    flat_hash_map<SegmentId, uint32_t>& segment_id_to_index) {
  std::vector<SubsetDefinition> segments;
  unsigned index = 0;

  if (!config.feature_segments().empty()) {
    for (const auto& [id, features] : config.feature_segments()) {
      SubsetDefinition def;
      def.feature_tags = TagValues(features);
      segments.push_back(def);
      segment_id_to_index[SegmentId{.feature = true, .id_value = id}] = index++;
    }
  } else if (config.generate_feature_segments()) {
    uint32_t id = 0;
    for (hb_tag_t tag : font_features) {
      if (DefaultFeatureTags().contains(tag) ||
          init_segment.feature_tags.contains(tag)) {
        continue;
      }
      SubsetDefinition def;
      def.feature_tags = {tag};
      segments.push_back(def);
      segment_id_to_index[SegmentId{.feature = true, .id_value = id++}] =
          index++;
    }
  }

  if (config.segments().empty()) {
    // No segments provided set up our own. Each codepoint in the font is mapped
    // to one segment. segment id's are the codepoint values.
    for (hb_codepoint_t cp : font_codepoints) {
      if (init_segment.codepoints.contains(cp)) {
        continue;
      }

      segments.push_back(SubsetDefinition{cp});
      segment_id_to_index[SegmentId{.id_value = cp}] = index++;
    }
    return segments;
  }

  // protobuf maps are unordered, so to get a consistent iteration order
  // first convert to an ordered map (on id).
  absl::btree_map<uint32_t, SegmentProto> ordered(config.segments().begin(),
                                                  config.segments().end());

  for (const auto& [id, segment] : ordered) {
    segment_id_to_index[SegmentId{.id_value = id}] = index++;
    SubsetDefinition def = SegmentProtoToSubsetDefinition(segment);
    def.codepoints.intersect(font_codepoints);
    segments.push_back(def);
  }

  return segments;
}

// These two helpers intentionally read the deprecated single frequency data set
// fields to keep older configs working, so suppress the deprecation warnings.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

// Converts the deprecated single frequency data set fields on a cost
// configuration into the equivalent FrequencyDataConfig.
static FrequencyDataConfig LegacyFrequencyDataConfig(
    const CostConfiguration& config) {
  FrequencyDataConfig freq_config;
  if (!config.built_in_freq_data_name().empty()) {
    freq_config.set_built_in_freq_data_name(config.built_in_freq_data_name());
  } else {
    freq_config.set_path_to_frequency_data(config.path_to_frequency_data());
  }

  freq_config.set_use_bigrams(config.use_bigrams());

  if (config.has_initial_font_merge_threshold()) {
    freq_config.set_initial_font_merge_threshold(
        config.initial_font_merge_threshold());
  }

  if (config.has_initial_font_merge_probability_threshold()) {
    freq_config.set_initial_font_merge_probability_threshold(
        config.initial_font_merge_probability_threshold());
  }

  return freq_config;
}

// Returns true if config has one of the deprecated single frequency data set
// fields set.
static bool HasLegacyFrequencyData(const CostConfiguration& config) {
  return !config.path_to_frequency_data().empty() ||
         !config.built_in_freq_data_name().empty();
}

static StatusOr<TableKeyedSegmentMode> ResolveTableKeyedSegmentMode(
    const SegmenterConfig& config) {
  if (config.has_generate_table_keyed_segments() &&
      config.has_generate_table_keyed_segments_mode()) {
    return absl::InvalidArgumentError(
        "Segmenter config must not specify both "
        "'generate_table_keyed_segments_mode' and the deprecated "
        "'generate_table_keyed_segments' field.");
  }

  if (config.has_generate_table_keyed_segments()) {
    return config.generate_table_keyed_segments() ? FROM_MERGE_GROUPS : NONE;
  }

  return config.generate_table_keyed_segments_mode();
}

static absl::Status ValidateConditionAnalysisAndUnmappedGlyphs(
    const SegmenterConfig& config) {
  if (config.condition_analysis_mode() != DEP_GRAPH_ONLY &&
      config.condition_analysis_mode() != DEP_GRAPH_ONLY_WITH_SIMPLIFICATION) {
    return absl::InvalidArgumentError(
        "Closure-based condition_analysis_mode values are deprecated and "
        "unsupported; use DEP_GRAPH_ONLY or "
        "DEP_GRAPH_ONLY_WITH_SIMPLIFICATION.");
  }
  if (config.unmapped_glyph_handling() != FIND_CONDITIONS) {
    return absl::InvalidArgumentError(
        "unmapped_glyph_handling is deprecated and must be FIND_CONDITIONS.");
  }
  return absl::OkStatus();
}

#pragma GCC diagnostic pop

StatusOr<MergeStrategy::ProbabilityProfile>
SegmenterConfigUtil::ProtoToProbabilityProfile(
    const FrequencyDataConfig& config, const CodepointSet& font_codepoints,
    CodepointSet& covered_codepoints) {
  if (config.path_to_frequency_data().empty() &&
      config.built_in_freq_data_name().empty()) {
    return absl::InvalidArgumentError(
        "Path to frequency data must be provided.");
  }

  UnicodeFrequencies freq =
      !config.built_in_freq_data_name().empty()
          ? TRY(GetFrequencyData(config.built_in_freq_data_name(), true,
                                 font_codepoints))
          : TRY(GetFrequencyData(config.path_to_frequency_data(), false,
                                 font_codepoints));

  covered_codepoints.union_set(freq.CoveredCodepoints());

  MergeStrategy::ProbabilityProfile profile =
      config.use_bigrams()
          ? TRY(MergeStrategy::ProbabilityProfile::Bigram(std::move(freq)))
          : TRY(MergeStrategy::ProbabilityProfile::Unigram(std::move(freq)));

  if (config.has_initial_font_merge_threshold()) {
    profile.init_font_merge_threshold = config.initial_font_merge_threshold();
  }

  if (config.has_initial_font_merge_probability_threshold()) {
    profile.init_font_merge_probability_threshold =
        config.initial_font_merge_probability_threshold();
  }

  return profile;
}

StatusOr<MergeStrategy> SegmenterConfigUtil::ProtoToCostStrategy(
    const CostConfiguration& base, const CostConfiguration& config,
    CodepointSet& covered_codepoints, const CodepointSet& font_codepoints) {
  CostConfiguration merged = base;
  merged.MergeFrom(config);

  // MergeFrom() concatenates repeated fields, but frequency data sets specified
  // on a merge group are intended to replace, not extend, those from the base
  // config.
  if (!config.frequency_data().empty() && !base.frequency_data().empty()) {
    merged.clear_frequency_data();
    for (const auto& freq_config : config.frequency_data()) {
      *merged.add_frequency_data() = freq_config;
    }
  }

  std::vector<FrequencyDataConfig> freq_configs(merged.frequency_data().begin(),
                                                merged.frequency_data().end());
  if (!freq_configs.empty() && HasLegacyFrequencyData(merged)) {
    return absl::InvalidArgumentError(
        "Cost configuration must not specify both 'frequency_data' and the "
        "deprecated single frequency data set fields.");
  }

  if (freq_configs.empty()) {
    if (!HasLegacyFrequencyData(merged)) {
      return absl::InvalidArgumentError(
          "Path to frequency data must be provided.");
    }
    freq_configs.push_back(LegacyFrequencyDataConfig(merged));
  }

  covered_codepoints.clear();
  std::optional<MergeStrategy> strategy;
  for (const auto& freq_config : freq_configs) {
    MergeStrategy::ProbabilityProfile profile = TRY(ProtoToProbabilityProfile(
        freq_config, font_codepoints, covered_codepoints));

    if (!strategy.has_value()) {
      strategy = MergeStrategy::CostBased(std::move(profile),
                                          merged.network_overhead_cost(),
                                          merged.min_group_size());
    } else {
      strategy->AddProbabilityProfile(std::move(profile));
    }
  }

  strategy->SetUsePatchMerges(merged.experimental_use_patch_merges());

  strategy->SetOptimizationCutoffFraction(
      merged.optimization_cutoff_fraction());
  strategy->SetBestCaseSizeReductionFraction(
      merged.best_case_size_reduction_fraction());

  return *std::move(strategy);
}

SegmentSet SegmenterConfigUtil::MapToIndices(
    const SegmentsProto& segments,
    const flat_hash_map<SegmentId, uint32_t>& id_to_index) {
  SegmentSet mapped;
  for (uint32_t s_id : segments.values()) {
    auto it = id_to_index.find(SegmentId{.id_value = s_id});
    if (it == id_to_index.end()) {
      // There's no segment associated with this id, for example because the
      // segment's codepoints are all in the initial font or not in the font
      // at all. Nothing to add to the group.
      continue;
    }
    mapped.insert(it->second);
  }
  return mapped;
}

static MergeStrategy ProtoToStrategy(const HeuristicConfiguration& base,
                                     const HeuristicConfiguration& config) {
  HeuristicConfiguration merged = base;
  merged.MergeFrom(config);
  return MergeStrategy::Heuristic(merged.min_patch_size(),
                                  merged.max_patch_size(),
                                  merged.min_group_size());
}

StatusOr<std::pair<SegmentSet, MergeStrategy>>
SegmenterConfigUtil::ProtoToMergeGroup(
    const std::vector<SubsetDefinition>& segments,
    const flat_hash_map<SegmentId, uint32_t>& id_to_index,
    const HeuristicConfiguration& base_heuristic,
    const CostConfiguration& base_cost, const MergeGroup& group,
    const CodepointSet& font_codepoints) {
  SegmentSet segment_indices;
  for (uint32_t feature_group_id : group.feature_segment_ids().values()) {
    segment_indices.insert(id_to_index.at(
        SegmentId{.feature = true, .id_value = feature_group_id}));
  }

  MergeStrategy strategy = MergeStrategy::None();

  if (group.has_cost_config()) {
    CodepointSet covered_codepoints;
    strategy = TRY(ProtoToCostStrategy(base_cost, group.cost_config(),
                                       covered_codepoints, font_codepoints));

    if (group.has_segment_ids()) {
      segment_indices.union_set(MapToIndices(group.segment_ids(), id_to_index));
    } else if (!id_to_index.empty()) {
      for (const auto& [_, index] : id_to_index) {
        if (segments[index].codepoints.intersects(covered_codepoints)) {
          segment_indices.insert(index);
        }
      }
    }

    strategy.SetPreClosureGroupSize(group.preprocess_merging_group_size());
    strategy.SetPreClosureProbabilityThreshold(
        group.preprocess_merging_probability_threshold());
  } else {
    if (group.has_segment_ids()) {
      segment_indices.union_set(MapToIndices(group.segment_ids(), id_to_index));
    } else if (!id_to_index.empty()) {
      // For heuristic, the default segment set is just all segments.
      segment_indices.insert_range(0, id_to_index.size() - 1);
    }

    strategy = ProtoToStrategy(base_heuristic, group.heuristic_config());

    strategy.SetPreClosureGroupSize(group.preprocess_merging_group_size());
    strategy.SetPreClosureProbabilityThreshold(1.0);
  }

  if (group.has_name()) {
    strategy.SetName(group.name());
  }

  return std::make_pair(segment_indices, strategy);
}

StatusOr<btree_map<SegmentSet, MergeStrategy>>
SegmenterConfigUtil::ConfigToMergeGroups(
    const SegmenterConfig& config, const CodepointSet& font_codepoints,
    const btree_set<hb_tag_t>& font_features,
    std::vector<SubsetDefinition>& segments) {
  TRYV(ValidateConditionAnalysisAndUnmappedGlyphs(config));

  if (config.target_mode() == UNICODE_RANGE &&
      (!config.feature_segments().empty() ||
       config.generate_feature_segments())) {
    return absl::InvalidArgumentError(
        "Feature segments are not supported when target_mode is "
        "UNICODE_RANGE.");
  }

  SubsetDefinition initial_segment =
      SegmentProtoToSubsetDefinition(config.initial_segment());

  flat_hash_map<SegmentId, uint32_t> segment_id_to_index;
  segments = ConfigToSegments(config, initial_segment, font_codepoints,
                              font_features, segment_id_to_index);

  btree_map<SegmentSet, MergeStrategy> merge_groups;
  for (const auto& merge_group : config.merge_groups()) {
    merge_groups.insert(TRY(ProtoToMergeGroup(
        segments, segment_id_to_index, config.base_heuristic_config(),
        config.base_cost_config(), merge_group, font_codepoints)));
  }

  // If provided add a final merge group that applies to any segments not yet
  // covered.
  if (!config.has_ungrouped_config() || segments.empty()) {
    return merge_groups;
  }

  SegmentSet covered_segments;
  for (const auto& [segments, _] : merge_groups) {
    covered_segments.union_set(segments);
  }

  SegmentSet uncovered_segments;
  uncovered_segments.insert_range(0, segments.size() - 1);
  uncovered_segments.subtract(covered_segments);
  if (uncovered_segments.empty()) {
    // Final group is not needed.
    return merge_groups;
  }

  MergeStrategy strategy = ProtoToStrategy(config.base_heuristic_config(),
                                           config.ungrouped_config());
  strategy.SetName("Ungrouped");
  strategy.SetPreClosureGroupSize(
      config.preprocess_merging_group_size_for_ungrouped());
  strategy.SetPreClosureProbabilityThreshold(1.0);

  merge_groups.insert(std::make_pair(uncovered_segments, strategy));

  return merge_groups;
}

StatusOr<SegmentationResult> SegmenterConfigUtil::RunSegmenter(
    hb_face_t* face, const SegmenterConfig& config) {
  TRYV(ValidateConditionAnalysisAndUnmappedGlyphs(config));

  TableKeyedSegmentMode table_keyed_mode =
      TRY(ResolveTableKeyedSegmentMode(config));
  if (config.target_mode() == UNICODE_RANGE && table_keyed_mode != NONE) {
    return absl::InvalidArgumentError(
        "Table-keyed segments are not supported when target_mode is "
        "UNICODE_RANGE.");
  }

  CodepointSet font_codepoints = FontHelper::ToCodepointsSet(face);
  btree_set<hb_tag_t> font_features = FontHelper::GetFeatureTags(face);
  SubsetDefinition init_segment =
      SegmentProtoToSubsetDefinition(config.initial_segment());

  std::vector<SubsetDefinition> segments;
  btree_map<SegmentSet, MergeStrategy> merge_groups = TRY(
      ConfigToMergeGroups(config, font_codepoints, font_features, segments));

  ClosureGlyphSegmenter segmenter(
      config.brotli_quality(), config.brotli_quality_for_initial_font_merging(),
      config.condition_analysis_mode(), resolver_, config.target_mode(),
      config.disjoint_conditions_probability_threshold());

  GlyphSegmentation segmentation = TRY(segmenter.CodepointToGlyphSegments(
      face, init_segment, segments, merge_groups));

  SegmentationPlan plan = segmentation.ToSegmentationPlanProto();

  TRYV(ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, segmentation.InitialFontSegment(), table_keyed_mode));

  SegmentationPlan combined = config.base_segmentation_plan();
  combined.MergeFrom(plan);

  return SegmentationResult{
      std::move(segmentation),
      std::move(combined),
      std::move(merge_groups),
  };
}

}  // namespace ift::config