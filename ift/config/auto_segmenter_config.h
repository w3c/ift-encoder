#ifndef IFT_CONFIG_AUTO_SEGMENTER_CONFIG_H_
#define IFT_CONFIG_AUTO_SEGMENTER_CONFIG_H_

#include <optional>
#include <string>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "hb.h"
#include "ift/common/data_file_resolver.h"
#include "ift/common/int_set.h"
#include "ift/config/segmenter_config.pb.h"

namespace ift::config {

// Default cost (bytes) associated with making a network request.
static constexpr uint32_t kDefaultNetworkCost = 200;

class AutoSegmenterConfig {
 public:
  // Analyzes the provided font face and generates an appropriate segmenter
  // configuration.
  //
  // primary_script: an optional name of a script or language frequency data
  //                 file (e.g., "Script_cyrillic", "Language_fr").
  //                 Defaults to "Script_latin" if not provided.
  //
  // quality_level: ranges from 1-8, sets the segmenting time to segmentation
  //                quality tradeoff. Lower values have shorter segmenting
  //                times, high values have longer segmenting times but
  //                typically results in better segmentation quality.
  //
  // target_mode: the target format mode for the generated segmentation config
  //              (IFT or UNICODE_RANGE). Defaults to IFT.
  //
  // default_codepoints: optional set of codepoints to place into the initial
  //                     font (initial_segment.codepoints).
  //
  // additional_default_features: optional set of layout feature tags to place
  //                              into the initial font
  //                              (initial_segment.features).
  //
  // retained_name_ids: optional set of name ids whose name table records are
  //                    retained in the produced font
  //                    (base_segmentation_plan.subsetter_settings
  //                    .retained_name_ids). If empty the subsetter's default
  //                    set is retained.
  static absl::StatusOr<SegmenterConfig> GenerateConfig(
      hb_face_t* face, const ift::common::DataFileResolver& resolver,
      std::optional<std::string> primary_script = std::nullopt,
      std::optional<int> quality_level = std::nullopt,
      TargetMode target_mode = IFT,
      const ift::common::CodepointSet& default_codepoints = {},
      const absl::btree_set<hb_tag_t>& additional_default_features = {},
      const ift::common::IntSet& retained_name_ids = {});

  // Returns the base script for a given language.
  // For example, "Language_fr" -> "Script_latin".
  static absl::StatusOr<std::string> GetBaseScriptForLanguage(
      absl::string_view language);

 protected:
  AutoSegmenterConfig() = default;

  // Calculates an estimate of the number of table keyed patches needed
  // for num_segments with a graph of max_depth.
  //
  // Assumes the use of prefetch lists.
  static uint64_t EstimateTableKeyedPatchCount(uint32_t num_segments,
                                               uint32_t max_depth);

  static void ConfigureMaxDepth(uint32_t num_segments,
                                SegmentationPlan& base_plan);

  static int AutoPickQualityLevel(uint32_t codepoint_count,
                                  TargetMode target_mode = IFT);
};

}  // namespace ift::config

#endif  // IFT_CONFIG_AUTO_SEGMENTER_CONFIG_H_
