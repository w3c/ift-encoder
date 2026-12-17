#include "ift/config/auto_segmenter_config.h"

#include <google/protobuf/text_format.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "hb-subset.h"
#include "hb.h"
#include "ift/common/bazel_data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"
#include "ift/config/load_codepoints.h"

using ift::config::FIND_CONDITIONS;
using ift::config::SegmenterConfig;

namespace ift::config {
namespace {

using google::protobuf::TextFormat;
using ::ift::common::hb_blob_unique_ptr;
using ::ift::common::hb_face_unique_ptr;
using ::ift::common::make_hb_blob;
using ::ift::common::make_hb_face;
using ::ift::common::CodepointSet;
using ::ift::common::FontHelper;
using ::testing::AnyOfArray;
using ::testing::Contains;
using ::testing::Each;
using ::testing::Eq;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

class AutoSegmenterConfigTest : public ::testing::Test,
                                protected AutoSegmenterConfig {
 protected:
  AutoSegmenterConfigTest()
      : resolver(*ift::common::BazelDataFileResolver::CreateForTest()),
        face_(make_hb_face(nullptr)),
        cjk_face_(make_hb_face(nullptr)) {}

  std::shared_ptr<ift::common::DataFileResolver> resolver;

  void SetUp() override {
    auto loader = ift::common::TestFontLoader::Default().value();

    face_ = loader->LoadFace("ift/common/testdata/Roboto-Regular.ttf").value();

    cjk_face_ =
        loader->LoadFace("ift/common/testdata/NotoSansJP-Regular.ttf").value();
  }

  // Returns face reduced down to only the supplied codepoints.
  static hb_face_unique_ptr Subset(
      hb_face_t* face, const ift::common::CodepointSet& codepoints) {
    hb_subset_input_t* input = hb_subset_input_create_or_fail();
    for (hb_codepoint_t cp : codepoints) {
      hb_set_add(hb_subset_input_unicode_set(input), cp);
    }

    hb_face_unique_ptr subset = make_hb_face(hb_subset_or_fail(face, input));
    hb_subset_input_destroy(input);
    return subset;
  }

  hb_face_unique_ptr face_;
  hb_face_unique_ptr cjk_face_;
};

// A merge group: it's name and the list of frequency data sets it uses.
using ScriptGroup = std::pair<std::string, std::vector<std::string>>;

static std::vector<ScriptGroup> GetScripts(const SegmenterConfig& config) {
  std::vector<ScriptGroup> result;
  for (const auto& mg : config.merge_groups()) {
    std::vector<std::string> freq_data;
    for (const auto& config : mg.cost_config().frequency_data()) {
      freq_data.push_back(config.built_in_freq_data_name());
    }
    result.push_back({mg.name(), freq_data});
  }
  return result;
}

// Returns the names of the frequency data sets which have an initial font
// merge threshold configured.
static std::vector<std::string> GetScriptsWithInitialMergeThreshold(
    const SegmenterConfig& config) {
  std::vector<std::string> result;
  for (const auto& mg : config.merge_groups()) {
    for (const auto& config : mg.cost_config().frequency_data()) {
      if (config.has_initial_font_merge_threshold()) {
        result.push_back(config.built_in_freq_data_name());
      }
    }
  }
  return result;
}

// Returns the set of codepoints that the merge group named group_name is
// explicitly configured to cover. Returns nullopt if there's no such group or
// if it doesn't have an explicit coverage set (in which case coverage is
// derived from the groups frequency data).
static std::optional<ift::common::CodepointSet> GetSegmentIds(
    const SegmenterConfig& config, absl::string_view group_name) {
  for (const auto& mg : config.merge_groups()) {
    if (mg.name() != group_name || !mg.has_segment_ids()) {
      continue;
    }

    ift::common::CodepointSet result;
    for (uint32_t value : mg.segment_ids().values()) {
      result.insert(value);
    }
    return result;
  }
  return std::nullopt;
}

const ScriptGroup kCyrillic = {"Cyrillic", {"Script_cyrillic.riegeli"}};
const ScriptGroup kCyrillicGreek = {
    "Cyrillic+Greek", {"Script_cyrillic.riegeli", "Script_greek.riegeli"}};
const ScriptGroup kGreek = {"Greek", {"Script_greek.riegeli"}};
const ScriptGroup kSymbols = {"Symbols", {"Script_symbols.riegeli"}};
const ScriptGroup kLatin = {"Latin", {"Script_latin.riegeli"}};
const ScriptGroup kLatinCyrillic = {"Cyrillic+Latin", {"Script_cyrillic.riegeli", "Script_latin.riegeli"}};
const ScriptGroup kLanguageFr = {"Language_fr", {"Language_fr.riegeli"}};
const ScriptGroup kFallback = {"Fallback", {"fallback.riegeli"}};
// Most of the emoji code points in the font are ones shared with latin
// (digits, #, *, (c), (R), TM) so emoji is grouped with latin. Emoji also
// shares enough of its probability mass with symbols to pull symbols into the
// same group.
const ScriptGroup kEmojiLatinAndSymbols = {
    "Emoji+Latin+Symbols",
    {"Script_emoji.riegeli", "Script_latin.riegeli", "Script_symbols.riegeli"}};
const ScriptGroup kCJK = {
    "Chinese-simplified+Chinese-traditional+Japanese+Korean",
    {"Script_chinese-simplified.riegeli@*",
     "Script_chinese-traditional.riegeli@*", "Script_japanese.riegeli@*",
     "Script_korean.riegeli@*"}};
const ScriptGroup kJapanese = {"Japanese", {"Script_japanese.riegeli@*"}};
// The CJK scripts left over once an explicitly specified japanese primary
// script has been split out into it's own group.
const ScriptGroup kCJKWithoutJapanese = {
    "Chinese-simplified+Chinese-traditional+Korean",
    {"Script_chinese-simplified.riegeli@*",
     "Script_chinese-traditional.riegeli@*", "Script_korean.riegeli@*"}};
const ScriptGroup kLanguageZhHans = {"Language_zh-Hans",
                                     {"Language_zh-Hans.riegeli@*"}};
const ScriptGroup kRemainingWithoutZhHans = {
    "Chinese-traditional+Cyrillic+Emoji+Japanese+Korean+Latin+Symbols",
    {"Script_chinese-traditional.riegeli@*", "Script_cyrillic.riegeli",
     "Script_emoji.riegeli", "Script_japanese.riegeli@*",
     "Script_korean.riegeli@*", "Script_latin.riegeli",
     "Script_symbols.riegeli"}};
const ScriptGroup kUnifiedCJK = {"CJK", {"Script_CJK.riegeli@*"}};

TEST_F(AutoSegmenterConfigTest, Roboto_UnspecifiedPrimary) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(
      GetScripts(*config_or),
      UnorderedElementsAre(kLatin, kSymbols, kCyrillic, kGreek, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_latin.riegeli"));

  std::string config_string;
  TextFormat::PrintToString(*config_or, &config_string);
  ASSERT_EQ(config_string, R"(brotli_quality: 11
brotli_quality_for_initial_font_merging: 11
base_heuristic_config {
  min_patch_size: 2500
  max_patch_size: 20000
  min_group_size: 4
}
base_cost_config {
  network_overhead_cost: 200
  min_group_size: 4
  optimization_cutoff_fraction: 0.005
  experimental_use_patch_merges: true
}
ungrouped_config {
  min_patch_size: 2500
  max_patch_size: 20000
  min_group_size: 4
}
preprocess_merging_group_size_for_ungrouped: 12
merge_groups {
  name: "Cyrillic"
  preprocess_merging_group_size: 4
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "Script_cyrillic.riegeli"
      use_bigrams: true
    }
  }
}
merge_groups {
  name: "Greek"
  preprocess_merging_group_size: 4
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "Script_greek.riegeli"
      use_bigrams: true
    }
  }
}
merge_groups {
  name: "Latin"
  preprocess_merging_group_size: 4
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "Script_latin.riegeli"
      use_bigrams: true
      initial_font_merge_threshold: -160
      initial_font_merge_probability_threshold: 0.25
    }
  }
}
merge_groups {
  name: "Symbols"
  preprocess_merging_group_size: 4
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "Script_symbols.riegeli"
      use_bigrams: true
    }
  }
}
merge_groups {
  name: "Fallback"
  preprocess_merging_group_size: 4
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "fallback.riegeli"
      use_bigrams: true
    }
  }
}
base_segmentation_plan {
  jump_ahead: 2
  use_prefetch_lists: true
}
generate_feature_segments: true
condition_analysis_mode: DEP_GRAPH_ONLY
generate_table_keyed_segments_mode: FROM_FREQ_DATA
)");
}

TEST_F(AutoSegmenterConfigTest, EstimateTableKeyedPatchCount) {
  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(3, 3), 12);
  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(3, 2), 6);
  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(3, 1), 1);

  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(4, 4), 32);
  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(4, 3), 22);
  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(4, 2), 8);
  ASSERT_EQ(AutoSegmenterConfig::EstimateTableKeyedPatchCount(4, 1), 1);
}

TEST_F(AutoSegmenterConfigTest, Roboto_ScriptCyrillic) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                       "Script_cyrillic");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(
      GetScripts(*config_or),
      UnorderedElementsAre(kLatin, kSymbols, kCyrillic, kGreek, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_cyrillic.riegeli"));
}

TEST_F(AutoSegmenterConfigTest, Roboto_LanguageFr) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                       "Language_fr");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLanguageFr, kSymbols, kCyrillicGreek,
                                   kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Language_fr.riegeli"));
}

TEST_F(AutoSegmenterConfigTest, NotoSansJP_UnspecifiedPrimary) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto config_or =
      AutoSegmenterConfig::GenerateConfig(cjk_face_.get(), *resolver);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  // The individual CJK scripts heavily overlap each other so they are
  // combined into a single merge group.
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kEmojiLatinAndSymbols, kGreek, kCyrillic,
                                   kCJK, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_latin.riegeli"));
  EXPECT_EQ(config_or->base_segmentation_plan().max_depth(), 4);
}

TEST_F(AutoSegmenterConfigTest, NotoSansJP_ScriptCJK) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto config_or = AutoSegmenterConfig::GenerateConfig(cjk_face_.get(),
                                                       *resolver, "Script_CJK");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  // The unified CJK data set replaces all of the individual CJK scripts.
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kEmojiLatinAndSymbols, kGreek, kCyrillic,
                                   kUnifiedCJK, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_CJK.riegeli@*"));
  EXPECT_EQ(config_or->base_segmentation_plan().max_depth(), 6);
}

TEST_F(AutoSegmenterConfigTest, NotoSansJP_ScriptJapanese) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      cjk_face_.get(), *resolver, "Script_japanese");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  // Japanese has been explicitly selected as the primary script so it's given
  // a merge group of it's own (which biases merging towards optimizing
  // japanese). The remaining CJK scripts get a second group.
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kEmojiLatinAndSymbols, kGreek, kCyrillic,
                                   kJapanese, kCJKWithoutJapanese, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_japanese.riegeli@*"));

  // The primary script's group covers everything it's frequency data covers,
  // so it doesn't need an explicit coverage.
  EXPECT_FALSE(GetSegmentIds(*config_or, kJapanese.first).has_value());

  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  // The second group is configured to cover only the codepoints which are
  // not covered by the japanese group.
  auto covered = GetSegmentIds(*config_or, kCJKWithoutJapanese.first);
  ASSERT_TRUE(covered.has_value());
  EXPECT_FALSE(covered->empty());
  EXPECT_FALSE(
      covered->intersects(freq_list->at("Script_japanese.riegeli@*")));

  CodepointSet font_unicodes = FontHelper::ToCodepointsSet(cjk_face_.get());
  CodepointSet expected;
  for (const auto& script : kCJKWithoutJapanese.second) {
    CodepointSet remaining_script_codepoints = freq_list->at(script);
    remaining_script_codepoints.intersect(font_unicodes);
    remaining_script_codepoints.subtract(freq_list->at("Script_japanese.riegeli@*"));
    ASSERT_TRUE(remaining_script_codepoints.is_subset_of(*covered));
    expected.union_set(remaining_script_codepoints);
  }
  ASSERT_EQ(*covered, expected);
}

TEST_F(AutoSegmenterConfigTest, NotoSansJP_LanguageZhHans) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      cjk_face_.get(), *resolver, "Language_zh-Hans");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kGreek, kLanguageZhHans,
                                   kRemainingWithoutZhHans, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Language_zh-Hans.riegeli@*"));

  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  EXPECT_FALSE(GetSegmentIds(*config_or, kLanguageZhHans.first).has_value());

  auto covered = GetSegmentIds(*config_or, kRemainingWithoutZhHans.first);
  ASSERT_TRUE(covered.has_value());
  EXPECT_FALSE(covered->empty());
  EXPECT_FALSE(
      covered->intersects(freq_list->at("Language_zh-Hans.riegeli@*")));
}

TEST_F(AutoSegmenterConfigTest, NotoSansJP_PrimaryScriptCoversWholeGroup) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  // Reduce the font down to only the codepoints which the japanese frequency
  // data covers. Emoji is excluded as well, otherwise the handful of emoji
  // codepoints that remain would be pulled into the CJK merge group.
  CodepointSet subset_codepoints = freq_list->at("Script_japanese.riegeli@*");
  subset_codepoints.subtract(freq_list->at("Script_emoji.riegeli"));
  hb_face_unique_ptr subset = Subset(cjk_face_.get(), subset_codepoints);
  ASSERT_TRUE(subset.get());

  // The other CJK scripts are still present in the subsetted font and are
  // still grouped together with japanese.
  auto config_or =
      AutoSegmenterConfig::GenerateConfig(subset.get(), *resolver);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or), Contains(kCJK));

  // However japanese covers all of the codepoints in the font, so once it's
  // split out into it's own group there's nothing left for the other CJK
  // scripts to cover and no group is created for them.
  config_or = AutoSegmenterConfig::GenerateConfig(subset.get(), *resolver,
                                                  "Script_japanese");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or), Contains(kJapanese));
  EXPECT_THAT(GetScripts(*config_or), Not(Contains(kCJKWithoutJapanese)));
  for (const auto& [name, data_sets] : GetScripts(*config_or)) {
    EXPECT_THAT(data_sets, Each(Not(AnyOfArray(kCJKWithoutJapanese.second))))
        << "in merge group " << name;
  }
}

TEST_F(AutoSegmenterConfigTest, PrimaryScriptNotInFont) {
  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  // Explicitly specified primary script with no codepoints in the font.
  CodepointSet no_arabic = FontHelper::ToCodepointsSet(face_.get());
  no_arabic.subtract(freq_list->at("Script_arabic.riegeli"));
  hb_face_unique_ptr no_arabic_subset = Subset(face_.get(), no_arabic);
  ASSERT_TRUE(no_arabic_subset.get());

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      no_arabic_subset.get(), *resolver, "Script_arabic");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(
      GetScripts(*config_or),
      UnorderedElementsAre(kLatin, kSymbols, kCyrillic, kGreek, kFallback));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_or).empty());

  // Subset Roboto to only Cyrillic codepoints that are not in Latin, so the
  // default primary script (Script_latin) has no codepoints in the font.
  CodepointSet cyrillic_only = freq_list->at("Script_cyrillic.riegeli");
  cyrillic_only.subtract(freq_list->at("Script_latin.riegeli"));
  hb_face_unique_ptr cyrillic_subset = Subset(face_.get(), cyrillic_only);
  ASSERT_TRUE(cyrillic_subset.get());

  config_or =
      AutoSegmenterConfig::GenerateConfig(cyrillic_subset.get(), *resolver);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or), UnorderedElementsAre(kCyrillic));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_or).empty());

  // Subset Roboto to Latin codepoints that are not covered by Language_fr.
  // Script_latin is detected, and since Language_fr has no codepoints in the
  // subset, Language_fr should not be added and Script_latin should remain.
  CodepointSet latin_without_fr = freq_list->at("Script_latin.riegeli");
  latin_without_fr.subtract(freq_list->at("Language_fr.riegeli"));
  hb_face_unique_ptr latin_no_fr_subset = Subset(face_.get(), latin_without_fr);
  ASSERT_TRUE(latin_no_fr_subset.get());

  config_or = AutoSegmenterConfig::GenerateConfig(latin_no_fr_subset.get(),
                                                  *resolver, "Language_fr");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or), Contains(kLatin));
  EXPECT_THAT(GetScripts(*config_or), Not(Contains(kLanguageFr)));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_or).empty());

  // Subset Roboto to a single Latin codepoint ('a'): DetectScripts requires
  // > 1 unique codepoint, but ApplyPrimaryScript still adds Script_latin
  // because its frequency data covers at least one codepoint in the font.
  hb_face_unique_ptr single_latin_subset =
      Subset(face_.get(), CodepointSet{'a'});
  ASSERT_TRUE(single_latin_subset.get());

  config_or =
      AutoSegmenterConfig::GenerateConfig(single_latin_subset.get(), *resolver);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(GetScripts(*config_or), UnorderedElementsAre(kLatin));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_latin.riegeli"));
}

TEST_F(AutoSegmenterConfigTest, Roboto_ScriptNotFound) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                       "Script_foobar");
  EXPECT_EQ(config_or.status().code(), absl::StatusCode::kNotFound);
}

TEST_F(AutoSegmenterConfigTest, Roboto_LanguageNotFound) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                       "Language_foobar");
  EXPECT_EQ(config_or.status().code(), absl::StatusCode::kNotFound);
}

TEST_F(AutoSegmenterConfigTest, Roboto_InvalidPrefix) {
  auto config_or =
      AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver, "Foo_latin");
  EXPECT_EQ(config_or.status().code(), absl::StatusCode::kInternal);
}

TEST_F(AutoSegmenterConfigTest, Roboto_FullFileName_Script) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(
      face_.get(), *resolver, "Script_cyrillic.riegeli");
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_THAT(
      GetScripts(*config_or),
      UnorderedElementsAre(kLatin, kSymbols, kCyrillic, kGreek, kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Script_cyrillic.riegeli"));
}

TEST_F(AutoSegmenterConfigTest, Roboto_FullFileName_Language) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                       "Language_fr.riegeli");
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLanguageFr, kSymbols, kCyrillicGreek,
                                   kFallback));
  EXPECT_THAT(GetScriptsWithInitialMergeThreshold(*config_or),
              UnorderedElementsAre("Language_fr.riegeli"));
}

TEST_F(AutoSegmenterConfigTest, LanguageMappingsExist) {
  auto built_in_freqs_or = ift::config::BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(built_in_freqs_or.ok());
  for (const auto& [file_name, _] : *built_in_freqs_or) {
    if (!absl::StartsWith(file_name, "Language_")) continue;
    std::string language = file_name;
    size_t dot_pos = language.find('.');
    if (dot_pos != std::string::npos) language = language.substr(0, dot_pos);
    auto base_script = AutoSegmenterConfig::GetBaseScriptForLanguage(language);
    ASSERT_TRUE(base_script.ok())
        << "No mapping for " << language << ": " << base_script.status();
  }
}

// Returns the use_bigrams setting of every frequency data set in the config.
static std::vector<bool> GetUseBigrams(const SegmenterConfig& config) {
  std::vector<bool> result;
  for (const auto& mg : config.merge_groups()) {
    for (const auto& freq_config : mg.cost_config().frequency_data()) {
      result.push_back(freq_config.use_bigrams());
    }
  }
  return result;
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
bool HasUnmappedGlyphHandling(const SegmenterConfig& config) {
  return config.has_unmapped_glyph_handling();
}
UnmappedGlyphHandling GetUnmappedGlyphHandling(const SegmenterConfig& config) {
  return config.unmapped_glyph_handling();
}
#pragma GCC diagnostic pop

TEST_F(AutoSegmenterConfigTest, AutoPickQualityThresholds) {
  EXPECT_EQ(AutoPickQualityLevel(1, IFT), 7);
  EXPECT_EQ(AutoPickQualityLevel(3200, IFT), 7);
  EXPECT_EQ(AutoPickQualityLevel(3201, IFT), 6);
  EXPECT_EQ(AutoPickQualityLevel(3500, IFT), 6);
  EXPECT_EQ(AutoPickQualityLevel(3501, IFT), 5);
  EXPECT_EQ(AutoPickQualityLevel(10200, IFT), 5);
  EXPECT_EQ(AutoPickQualityLevel(10201, IFT), 2);
  EXPECT_EQ(AutoPickQualityLevel(50000, IFT), 2);

  EXPECT_EQ(AutoPickQualityLevel(1, UNICODE_RANGE), 7);
  EXPECT_EQ(AutoPickQualityLevel(3200, UNICODE_RANGE), 7);
  EXPECT_EQ(AutoPickQualityLevel(3201, UNICODE_RANGE), 5);
  EXPECT_EQ(AutoPickQualityLevel(3400, UNICODE_RANGE), 5);
  EXPECT_EQ(AutoPickQualityLevel(3401, UNICODE_RANGE), 4);
  EXPECT_EQ(AutoPickQualityLevel(3800, UNICODE_RANGE), 4);
  EXPECT_EQ(AutoPickQualityLevel(3801, UNICODE_RANGE), 3);
  EXPECT_EQ(AutoPickQualityLevel(17200, UNICODE_RANGE), 3);
  EXPECT_EQ(AutoPickQualityLevel(17201, UNICODE_RANGE), 2);
  EXPECT_EQ(AutoPickQualityLevel(50000, UNICODE_RANGE), 2);
}

TEST_F(AutoSegmenterConfigTest, AutoPickQualityByTargetMode) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";
  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  // Build a 5,000-codepoint subset of NotoSansJP (covered by Japanese
  // frequency data, with layout features stripped so closure analysis stays
  // fast in unoptimized builds):
  // - Standard IFT mode auto-picks quality 5 ((3,500, 10,200]).
  // - UNICODE_RANGE mode auto-picks quality 3 ((3,800, 17,200]).
  CodepointSet japanese_in_font = freq_list->at("Script_japanese.riegeli@*");
  japanese_in_font.intersect(FontHelper::ToCodepointsSet(cjk_face_.get()));
  ASSERT_GE(japanese_in_font.size(), 5000u);

  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  uint32_t count = 0;
  for (hb_codepoint_t cp : japanese_in_font) {
    hb_set_add(hb_subset_input_unicode_set(input), cp);
    if (++count == 5000) {
      break;
    }
  }
  hb_set_clear(
      hb_subset_input_set(input, HB_SUBSET_SETS_LAYOUT_FEATURE_TAG));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(cjk_face_.get(), input));
  hb_subset_input_destroy(input);
  ASSERT_EQ(FontHelper::ToCodepointsSet(subset_face.get()).size(), 5000u);

  auto ift_config = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, IFT);
  ASSERT_TRUE(ift_config.ok()) << ift_config.status();
  EXPECT_EQ(ift_config->brotli_quality(), 9);
  EXPECT_EQ(ift_config->base_cost_config().optimization_cutoff_fraction(),
            0.01);
  EXPECT_THAT(GetUseBigrams(*ift_config), Each(true));
  for (const auto& mg : ift_config->merge_groups()) {
    EXPECT_EQ(mg.preprocess_merging_probability_threshold(), 0.01);
  }

  auto ur_config = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(ur_config.ok()) << ur_config.status();
  EXPECT_EQ(ur_config->brotli_quality(), 0);
  EXPECT_EQ(ur_config->base_cost_config().optimization_cutoff_fraction(), 0.03);
  EXPECT_THAT(GetUseBigrams(*ur_config), Each(true));
  for (const auto& mg : ur_config->merge_groups()) {
    EXPECT_EQ(mg.preprocess_merging_probability_threshold(), 0.03);
  }

  // Explicit quality override still takes precedence over target-mode auto-pick.
  auto ur_override = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, 5, UNICODE_RANGE);
  ASSERT_TRUE(ur_override.ok()) << ur_override.status();
  EXPECT_EQ(ur_override->brotli_quality(), 9);
  EXPECT_EQ(ur_override->base_cost_config().optimization_cutoff_fraction(),
            0.01);
  EXPECT_THAT(GetUseBigrams(*ur_override), Each(true));
  for (const auto& mg : ur_override->merge_groups()) {
    EXPECT_EQ(mg.preprocess_merging_probability_threshold(), 0.01);
  }
}

TEST_F(AutoSegmenterConfigTest, QualityLevelForcing) {
  auto config_or = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                       std::nullopt, 1);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_EQ(config_or->brotli_quality(), 0);
  EXPECT_FALSE(HasUnmappedGlyphHandling(*config_or));
  EXPECT_EQ(GetUnmappedGlyphHandling(*config_or), FIND_CONDITIONS);
  EXPECT_THAT(GetUseBigrams(*config_or), Each(false));
  EXPECT_EQ(config_or->brotli_quality_for_initial_font_merging(), 0);
  EXPECT_EQ(config_or->base_cost_config().optimization_cutoff_fraction(), 0.05);

  auto config_or_8 = AutoSegmenterConfig::GenerateConfig(face_.get(), *resolver,
                                                         std::nullopt, 7);
  ASSERT_TRUE(config_or_8.ok()) << config_or_8.status();
  EXPECT_EQ(config_or_8->brotli_quality(), 11);
  EXPECT_FALSE(HasUnmappedGlyphHandling(*config_or_8));
  EXPECT_EQ(GetUnmappedGlyphHandling(*config_or_8), FIND_CONDITIONS);
  EXPECT_THAT(GetUseBigrams(*config_or_8), Each(true));
  EXPECT_EQ(config_or_8->brotli_quality_for_initial_font_merging(), 11);
  EXPECT_EQ(config_or_8->base_cost_config().optimization_cutoff_fraction(),
            0.005);
}

TEST_F(AutoSegmenterConfigTest, MaxDepthSelection) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  // The full font with Script_CJK has 7 scripts + 1 uncovered + 1 feature-only
  // = 9 table keyed segments: unlimited is 2304 (> 2048), max_depth 6 reduces
  // estimated patches to 1593.
  auto config_full = AutoSegmenterConfig::GenerateConfig(
      cjk_face_.get(), *resolver, "Script_CJK");
  ASSERT_TRUE(config_full.ok()) << config_full.status();
  EXPECT_EQ(config_full->base_segmentation_plan().max_depth(), 6);

  // Collect only the codepoints covered by the 7 scripts used with Script_CJK.
  CodepointSet covered_codepoints;
  for (const auto& [ _, scripts ] :
       {kEmojiLatinAndSymbols, kGreek, kCyrillic, kUnifiedCJK, kFallback}) {
    for (const std::string& script : scripts) {
      covered_codepoints.union_set(freq_list->at(script));
    }
  }
  covered_codepoints.intersect(FontHelper::ToCodepointsSet(cjk_face_.get()));

  // Removing uncovered codepoints leaves 7 scripts + 0 uncovered + 1
  // feature-only = 8 table keyed segments: unlimited is 1024 (<= 2048), so
  // max_depth is not set.
  hb_subset_input_t* input_no_uncovered = hb_subset_input_create_or_fail();
  for (hb_codepoint_t cp : covered_codepoints) {
    hb_set_add(hb_subset_input_unicode_set(input_no_uncovered), cp);
  }
  hb_set_invert(hb_subset_input_set(input_no_uncovered,
                                    HB_SUBSET_SETS_LAYOUT_FEATURE_TAG));
  hb_face_unique_ptr subset_no_uncovered =
      make_hb_face(hb_subset_or_fail(cjk_face_.get(), input_no_uncovered));
  hb_subset_input_destroy(input_no_uncovered);

  auto config_no_uncovered = AutoSegmenterConfig::GenerateConfig(
      subset_no_uncovered.get(), *resolver, "Script_CJK");
  ASSERT_TRUE(config_no_uncovered.ok()) << config_no_uncovered.status();
  EXPECT_FALSE(config_no_uncovered->base_segmentation_plan().has_max_depth());

  // Removing non-default layout features while keeping all codepoints leaves
  // 7 scripts + 1 uncovered + 0 feature-only = 8 table keyed segments:
  // unlimited is 1024 (<= 2048), so max_depth is not set.
  hb_subset_input_t* input_no_features = hb_subset_input_create_or_fail();
  hb_set_invert(hb_subset_input_unicode_set(input_no_features));
  hb_set_clear(hb_subset_input_set(input_no_features,
                                   HB_SUBSET_SETS_LAYOUT_FEATURE_TAG));
  hb_face_unique_ptr subset_no_features =
      make_hb_face(hb_subset_or_fail(cjk_face_.get(), input_no_features));
  hb_subset_input_destroy(input_no_features);

  auto config_no_features = AutoSegmenterConfig::GenerateConfig(
      subset_no_features.get(), *resolver, "Script_CJK");
  ASSERT_TRUE(config_no_features.ok()) << config_no_features.status();
  EXPECT_FALSE(config_no_features->base_segmentation_plan().has_max_depth());


}

TEST_F(AutoSegmenterConfigTest, ConfigureMaxDepth) {
  // Verify ConfigureMaxDepth thresholds and minimum max_depth floor of 3.
  {
    SegmentationPlan plan;
    ConfigureMaxDepth(8, plan);
    EXPECT_FALSE(plan.has_max_depth());
  }
  {
    SegmentationPlan plan;
    ConfigureMaxDepth(9, plan);
    EXPECT_EQ(plan.max_depth(), 6);
  }
  {
    SegmentationPlan plan;
    ConfigureMaxDepth(10, plan);
    EXPECT_EQ(plan.max_depth(), 5);
  }
  {
    SegmentationPlan plan;
    ConfigureMaxDepth(12, plan);
    EXPECT_EQ(plan.max_depth(), 4);
  }
  {
    SegmentationPlan plan;
    ConfigureMaxDepth(20, plan);
    EXPECT_EQ(plan.max_depth(), 3);
  }
  {
    // Even when max_depth = 3 exceeds 2048 estimated patches (40 segments at
    // max_depth 3 is 2380 patches), max_depth is not reduced below 3.
    SegmentationPlan plan;
    ConfigureMaxDepth(40, plan);
    EXPECT_EQ(plan.max_depth(), 3);
  }
}

TEST_F(AutoSegmenterConfigTest, Roboto_UnspecifiedPrimary_UnicodeRange) {
  // Since this config will specify explicit segment definitions, use a subsetted
  // version of Roboto.
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset {
    0x20,  // Shared w/ All
    0x301, // Shared w/ Latin + Cyrillic
    // Latin
    'A',
    'B',
    'C',
    // Greek
    0x384,
    0x385,
    0x394,
    // Cyrillic
    0x401,
    0x402,
    0x403,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face = make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(
      GetScripts(*config_or),
      UnorderedElementsAre(kLatinCyrillic, kGreek));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_or).empty());

  std::string config_string;
  TextFormat::PrintToString(*config_or, &config_string);
  // Because this is unicode range target mode, there's a few unique behaviours:
  // - Ignored for overlap codepoints present in multiple groups (ie. 0x20) are moved to exactly one group.
  // - This in turn requires explicit segment definitions for affected groups.
  // - Combining marks are not ignored for overlap detection so latin + cyrillic are grouped.
  ASSERT_EQ(config_string, R"(brotli_quality: 11
base_heuristic_config {
  min_patch_size: 5000
  max_patch_size: 100000
  min_group_size: 20
}
base_cost_config {
  network_overhead_cost: 200
  min_group_size: 20
  optimization_cutoff_fraction: 0.005
  experimental_use_patch_merges: false
}
ungrouped_config {
  min_patch_size: 5000
  max_patch_size: 100000
  min_group_size: 20
}
preprocess_merging_group_size_for_ungrouped: 1
merge_groups {
  name: "Cyrillic+Latin"
  segment_ids {
    values: 32
    values: 65
    values: 66
    values: 67
    values: 769
    values: 1025
    values: 1026
    values: 1027
  }
  preprocess_merging_group_size: 1
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "Script_cyrillic.riegeli"
      use_bigrams: true
    }
    frequency_data {
      built_in_freq_data_name: "Script_latin.riegeli"
      use_bigrams: true
    }
  }
}
merge_groups {
  name: "Greek"
  segment_ids {
    values: 900
    values: 901
    values: 916
  }
  preprocess_merging_group_size: 1
  preprocess_merging_probability_threshold: 0.0005
  cost_config {
    frequency_data {
      built_in_freq_data_name: "Script_greek.riegeli"
      use_bigrams: true
    }
  }
}
condition_analysis_mode: DEP_GRAPH_ONLY
target_mode: UNICODE_RANGE
)");
}

TEST_F(AutoSegmenterConfigTest, UnicodeRange_QualityLevels) {
  auto config_q1 = AutoSegmenterConfig::GenerateConfig(
      face_.get(), *resolver, std::nullopt, 1, UNICODE_RANGE);
  ASSERT_TRUE(config_q1.ok()) << config_q1.status();
  EXPECT_EQ(config_q1->target_mode(), UNICODE_RANGE);
  EXPECT_EQ(config_q1->brotli_quality(), 0);
  EXPECT_FALSE(HasUnmappedGlyphHandling(*config_q1));
  EXPECT_EQ(GetUnmappedGlyphHandling(*config_q1), FIND_CONDITIONS);
  EXPECT_FALSE(config_q1->has_brotli_quality_for_initial_font_merging());
  EXPECT_FALSE(config_q1->base_cost_config().experimental_use_patch_merges());
  EXPECT_THAT(GetUseBigrams(*config_q1), Each(false));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_q1).empty());

  auto config_q7 = AutoSegmenterConfig::GenerateConfig(
      face_.get(), *resolver, std::nullopt, 7, UNICODE_RANGE);
  ASSERT_TRUE(config_q7.ok()) << config_q7.status();
  EXPECT_EQ(config_q7->target_mode(), UNICODE_RANGE);
  EXPECT_EQ(config_q7->brotli_quality(), 11);
  EXPECT_FALSE(HasUnmappedGlyphHandling(*config_q7));
  EXPECT_EQ(GetUnmappedGlyphHandling(*config_q7), FIND_CONDITIONS);
  EXPECT_FALSE(config_q7->has_brotli_quality_for_initial_font_merging());
  EXPECT_FALSE(config_q7->base_cost_config().experimental_use_patch_merges());
  EXPECT_THAT(GetUseBigrams(*config_q7), Each(true));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_q7).empty());

  for (const SegmenterConfig* config : {&*config_q1, &*config_q7}) {
    EXPECT_EQ(config->base_cost_config().min_group_size(), 20);
    EXPECT_EQ(config->base_heuristic_config().min_group_size(), 20);
    EXPECT_EQ(config->base_heuristic_config().min_patch_size(), 5000);
    EXPECT_EQ(config->base_heuristic_config().max_patch_size(), 100000);
    EXPECT_EQ(config->ungrouped_config().min_group_size(), 20);
    EXPECT_EQ(config->ungrouped_config().min_patch_size(), 5000);
    EXPECT_EQ(config->ungrouped_config().max_patch_size(), 100000);
    EXPECT_EQ(config->preprocess_merging_group_size_for_ungrouped(), 1);
    for (const auto& mg : config->merge_groups()) {
      EXPECT_EQ(mg.preprocess_merging_group_size(), 1);
    }
  }
}

TEST_F(AutoSegmenterConfigTest, Roboto_InteractingScripts_UnicodeRange) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Latin
      'A',
      'B',
      'C',
      // Greek (0x386 is a composite glyph using 'A' as a component)
      0x384,
      0x385,
      0x386,
      // Cyrillic
      0x401,
      0x402,
      0x403,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  const ScriptGroup kGreekLatin = {
      "Greek+Latin", {"Script_greek.riegeli", "Script_latin.riegeli"}};
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kGreekLatin, kCyrillic));
}

TEST_F(AutoSegmenterConfigTest, UnicodeRange_PrimaryScriptSplitting) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      cjk_face_.get(), *resolver, "Script_japanese", std::nullopt,
      UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();
  EXPECT_EQ(config_or->target_mode(), UNICODE_RANGE);
  EXPECT_FALSE(config_or->has_base_segmentation_plan());

  const ScriptGroup kRemainingWithoutJapanese = {
      "Chinese-simplified+Chinese-traditional+Cyrillic+Emoji+Korean+Latin+"
      "Symbols+Fallback",
      {"Script_chinese-simplified.riegeli@*",
       "Script_chinese-traditional.riegeli@*", "Script_cyrillic.riegeli",
       "Script_emoji.riegeli", "Script_korean.riegeli@*",
       "Script_latin.riegeli", "Script_symbols.riegeli", "fallback.riegeli"}};

  EXPECT_THAT(
      GetScripts(*config_or),
      UnorderedElementsAre(kGreek, kJapanese, kRemainingWithoutJapanese));
  EXPECT_TRUE(GetScriptsWithInitialMergeThreshold(*config_or).empty());

  auto japanese_covered = GetSegmentIds(*config_or, kJapanese.first);
  ASSERT_TRUE(japanese_covered.has_value());
  EXPECT_FALSE(japanese_covered->empty());
  EXPECT_TRUE(japanese_covered->contains(0x20));

  auto remaining_covered =
      GetSegmentIds(*config_or, kRemainingWithoutJapanese.first);
  ASSERT_TRUE(remaining_covered.has_value());
  EXPECT_FALSE(remaining_covered->empty());
  EXPECT_FALSE(remaining_covered->intersects(*japanese_covered));
}

TEST_F(AutoSegmenterConfigTest, Ift_DefaultCodepointsAndFeatures) {
  CodepointSet default_cps{0x41, 0x42};
  absl::btree_set<hb_tag_t> default_features{HB_TAG('s', 'm', 'c', 'p')};

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      face_.get(), *resolver, std::nullopt, std::nullopt, IFT, default_cps,
      default_features);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(config_or->initial_segment().codepoints().values(),
              UnorderedElementsAre(0x41, 0x42));
  EXPECT_THAT(config_or->initial_segment().features().values(),
              UnorderedElementsAre("smcp"));
}

TEST_F(AutoSegmenterConfigTest, MaxDepth_AllFeaturesInDefaultFeatures) {
  ASSERT_TRUE(cjk_face_) << "NotoSansJP-Regular.ttf not found";

  auto freq_list = BuiltInFrequenciesList(*resolver);
  ASSERT_TRUE(freq_list.ok()) << freq_list.status();

  // Collect only the codepoints covered by the 7 scripts used with Script_CJK.
  CodepointSet covered_codepoints;
  for (const auto& [ _, scripts ] :
       {kEmojiLatinAndSymbols, kGreek, kCyrillic, kUnifiedCJK, kFallback}) {
    for (const std::string& script : scripts) {
      covered_codepoints.union_set(freq_list->at(script));
    }
  }
  covered_codepoints.intersect(FontHelper::ToCodepointsSet(cjk_face_.get()));

  // Font with no uncovered codepoints has 7 scripts + 1 feature-only = 8 table
  // keyed segments (no max_depth).
  // Now if we also put all non-default features in additional_default_features,
  // table keyed segments becomes 7 (still no max_depth).
  hb_subset_input_t* input_no_uncovered = hb_subset_input_create_or_fail();
  for (hb_codepoint_t cp : covered_codepoints) {
    hb_set_add(hb_subset_input_unicode_set(input_no_uncovered), cp);
  }
  hb_set_invert(hb_subset_input_set(input_no_uncovered,
                                    HB_SUBSET_SETS_LAYOUT_FEATURE_TAG));
  hb_face_unique_ptr subset_no_uncovered =
      make_hb_face(hb_subset_or_fail(cjk_face_.get(), input_no_uncovered));
  hb_subset_input_destroy(input_no_uncovered);

  auto non_default_features =
      FontHelper::GetNonDefaultFeatureTags(subset_no_uncovered.get());
  ASSERT_FALSE(non_default_features.empty());

  auto config = AutoSegmenterConfig::GenerateConfig(
      subset_no_uncovered.get(), *resolver, "Script_CJK", std::nullopt, IFT, {},
      non_default_features);
  ASSERT_TRUE(config.ok()) << config.status();
  EXPECT_FALSE(config->base_segmentation_plan().has_max_depth());
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_UnspecifiedPrimary_UnicodeRange_DefaultCodepoints) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset {
    0x20,  // Shared w/ All
    0x301, // Shared w/ Latin + Cyrillic
    // Latin
    'A',
    'B',
    'C',
    // Greek
    0x384,
    0x385,
    0x394,
    // Cyrillic
    0x401,
    0x402,
    0x403,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_set_clear(
      hb_subset_input_set(input, HB_SUBSET_SETS_LAYOUT_FEATURE_TAG));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  // Moving 0x20 and 0x301 to default_codepoints means they are in initial_segment
  // and do not cause Latin + Cyrillic to group or 0x20 to need explicit segment_ids.
  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE,
      {0x20, 0x301});
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(config_or->initial_segment().codepoints().values(),
              UnorderedElementsAre(0x20, 0x301));
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLatin, kCyrillic, kGreek));
  EXPECT_FALSE(GetSegmentIds(*config_or, kLatin.first).has_value());
  EXPECT_FALSE(GetSegmentIds(*config_or, kCyrillic.first).has_value());
  EXPECT_FALSE(GetSegmentIds(*config_or, kGreek.first).has_value());
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_InteractingScripts_UnicodeRange_DefaultCodepoints) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Latin
      'A',
      'B',
      'C',
      // Greek (0x386 is a composite glyph using 'A' as a component)
      0x384,
      0x385,
      0x386,
      // Cyrillic
      0x401,
      0x402,
      0x403,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  // Placing 'A' into default_codepoints means 'A' is in the initial segment
  // (available in all subsets), so Greek and Latin no longer interact on 'A'.
  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE,
      {'A'});
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(config_or->initial_segment().codepoints().values(),
              UnorderedElementsAre('A'));
  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kGreek, kLatin, kCyrillic));
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_UngroupedInteractingWithScript_UnicodeRange) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Latin
      'A',
      'B',
      'C',
      // Cyrillic
      0x401,
      0x402,
      0x403,
      // Greek Alpha (composite using 'A'; 1 Greek codepoint so ungrouped)
      0x391,
      // Math partial differential (1 Symbol codepoint so ungrouped; non-interacting)
      0x2202,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLatin, kCyrillic));

  auto latin_covered = GetSegmentIds(*config_or, kLatin.first);
  ASSERT_TRUE(latin_covered.has_value());
  EXPECT_EQ(*latin_covered, CodepointSet({'A', 'B', 'C', 0x391}));
  EXPECT_FALSE(GetSegmentIds(*config_or, kCyrillic.first).has_value());
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_TransitiveUngroupedInteraction_UnicodeRange) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Latin
      'A',
      'B',
      'C',
      // Cyrillic (0x436 is Cyrillic small letter zhe)
      0x401,
      0x402,
      0x436,
      // Ungrouped codepoints (not in any script's frequency data):
      // - 0x04c2 (uni04C2) is a composite glyph using 0x436 (in Cyrillic) and
      //   0x02d8 (breve)
      0x04c2,
      // - 0x02d8 (breve) interacts with 0x04c2, and thus transitively with
      //   Cyrillic
      0x02d8,
      // - 0x2202 (partialdiff) does not interact with anything
      0x2202,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLatin, kCyrillic));

  auto cyrillic_covered = GetSegmentIds(*config_or, kCyrillic.first);
  ASSERT_TRUE(cyrillic_covered.has_value());
  EXPECT_EQ(*cyrillic_covered,
            CodepointSet({0x02d8, 0x401, 0x402, 0x436, 0x04c2}));
  EXPECT_FALSE(GetSegmentIds(*config_or, kLatin.first).has_value());
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_UngroupedJoinsMultiScriptAndSplitsByPrimary_UnicodeRange) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Cyrillic
      0x401,
      0x436,  // Zhe
      0x43b,  // El
      // Latin (0x0102 is Abreve, composite of 'A' and breve 0x02d8)
      'A',
      'B',
      0x0102,
      // Ungrouped interacting only with Latin: Greek Alpha (uses 'A'; 1 Greek
      // codepoint so Greek is not detected)
      0x0391,
      // Ungrouped interacting only with Cyrillic: uni04C6 (uses 0x43b and
      // comma; not in any script frequency data)
      0x04c6,
      // Ungrouped interacting with both Cyrillic and Latin: uni04C2 (uses
      // 0x436 in Cyrillic and breve 0x02d8 used by 0x0102 in Latin; not in any
      // script frequency data)
      0x04c2,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  // Without explicitly specifying primary_script, 0x04c2 causes Cyrillic and
  // Latin to group. All three ungrouped codepoints are joined into
  // Cyrillic+Latin.
  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(GetScripts(*config_or), UnorderedElementsAre(kLatinCyrillic));
  auto cyrillic_latin_covered =
      GetSegmentIds(*config_or, kLatinCyrillic.first);
  ASSERT_TRUE(cyrillic_latin_covered.has_value());
  EXPECT_EQ(*cyrillic_latin_covered,
            CodepointSet({'A', 'B', 0x0102, 0x0391, 0x401, 0x436, 0x43b,
                          0x04c2, 0x04c6}));

  // With primary_script = "Script_latin", Cyrillic+Latin splits into Latin and
  // Cyrillic. Interacting ungrouped codepoints are assigned based on which
  // script they interacted with:
  // - 0x0391 interacted only with Latin -> Latin
  // - 0x04c6 interacted only with Cyrillic -> Cyrillic
  // - 0x04c2 interacted with both -> Latin (primary script takes precedence)
  // Because 0x04c2 uses 0x436 as a component, closure-aware splitting also
  // pulls 0x436 into Latin so that interacting codepoints stay in one group.
  auto split_config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, "Script_latin", std::nullopt,
      UNICODE_RANGE);
  ASSERT_TRUE(split_config_or.ok()) << split_config_or.status();

  EXPECT_THAT(GetScripts(*split_config_or),
              UnorderedElementsAre(kLatin, kCyrillic));

  auto latin_covered = GetSegmentIds(*split_config_or, kLatin.first);
  ASSERT_TRUE(latin_covered.has_value());
  EXPECT_EQ(*latin_covered,
            CodepointSet({'A', 'B', 0x0102, 0x0391, 0x0436, 0x04c2}));

  auto cyrillic_covered = GetSegmentIds(*split_config_or, kCyrillic.first);
  ASSERT_TRUE(cyrillic_covered.has_value());
  EXPECT_EQ(*cyrillic_covered, CodepointSet({0x401, 0x43b, 0x04c6}));
  EXPECT_FALSE(latin_covered->intersects(*cyrillic_covered));
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_InteractingScripts_SimplifiedCondition_UnicodeRange) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Latin (both 'i' and 0x0300 are in Script_latin.riegeli)
      'b',
      'c',
      'i',
      0x0300,
      // Cyrillic (0x0486 is in Script_cyrillic.riegeli; in Roboto ccmp
      // lookup, 'i' + {0x0300, 0x0486} triggers dotlessi, giving
      // s_latin AND (s_latin OR s_cyrillic) which simplifies to s_latin)
      0x0401,
      0x0402,
      0x0403,
      0x0486,
      // Non-interacting Greek
      0x0384,
      0x0385,
      0x0394,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLatinCyrillic, kGreek));
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_UngroupedInteractingWithScript_SimplifiedCondition_UnicodeRange) {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  ASSERT_TRUE(input);
  CodepointSet subset{
      // Latin (both 'i' and 0x0300 are in Script_latin.riegeli)
      'b',
      'c',
      'i',
      0x0300,
      // Non-interacting Cyrillic
      0x0401,
      0x0402,
      0x0403,
      // Ungrouped (only in fallback.riegeli, which has 1 codepoint so is not
      // detected as a script): 0x030f triggers dotlessi with 'i' just like
      // 0x0300, so the simplified condition for dotlessi is
      // s_latin AND (s_latin OR s_030f) -> s_latin, masking the interaction
      // between 0x030f and Latin.
      0x030f,
      // Non-interacting ungrouped codepoint (stays separate / fallback)
      0x2202,
  };
  subset.union_into(hb_subset_input_unicode_set(input));
  hb_face_unique_ptr subset_face =
      make_hb_face(hb_subset_or_fail(face_.get(), input));
  hb_subset_input_destroy(input);

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, std::nullopt, std::nullopt, UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(GetScripts(*config_or),
              UnorderedElementsAre(kLatin, kCyrillic));

  auto latin_covered = GetSegmentIds(*config_or, kLatin.first);
  ASSERT_TRUE(latin_covered.has_value());
  EXPECT_EQ(*latin_covered, CodepointSet({'b', 'c', 'i', 0x0300, 0x030f}));
  EXPECT_FALSE(GetSegmentIds(*config_or, kCyrillic.first).has_value());
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_ClosureAwarePrimarySplit_DirectAndTransitive_UnicodeRange) {
  // 0x0386 (Alphatonos) uses 'A' (in Latin) and tonos as components.
  // 0x0389 (Etatonos) uses 'H' (not mapped in subset) and tonos, so it
  // interacts transitively with Latin via 0x0386's shared tonos glyph.
  // 0x0394 (Delta) does not interact with Latin, 0x0386, or 0x0389.
  {
    hb_face_unique_ptr subset_face =
        Subset(face_.get(), {'A', 'B', 'C', 0x0386, 0x0389, 0x0394});
    ASSERT_TRUE(subset_face.get());

    auto config_or = AutoSegmenterConfig::GenerateConfig(
        subset_face.get(), *resolver, "Script_latin", std::nullopt,
        UNICODE_RANGE);
    ASSERT_TRUE(config_or.ok()) << config_or.status();

    EXPECT_THAT(GetScripts(*config_or), UnorderedElementsAre(kLatin, kGreek));

    auto latin_covered = GetSegmentIds(*config_or, kLatin.first);
    ASSERT_TRUE(latin_covered.has_value());
    EXPECT_EQ(*latin_covered, CodepointSet({'A', 'B', 'C', 0x0386, 0x0389}));

    auto greek_covered = GetSegmentIds(*config_or, kGreek.first);
    ASSERT_TRUE(greek_covered.has_value());
    EXPECT_EQ(*greek_covered, CodepointSet({0x0394}));
  }

  // When every codepoint in the remaining script interacts with the primary
  // script, all of them are pulled into primary and no remaining group is
  // emitted.
  {
    hb_face_unique_ptr subset_face =
        Subset(face_.get(), {'A', 'B', 'C', 0x0386, 0x0389});
    ASSERT_TRUE(subset_face.get());

    auto config_or = AutoSegmenterConfig::GenerateConfig(
        subset_face.get(), *resolver, "Script_latin", std::nullopt,
        UNICODE_RANGE);
    ASSERT_TRUE(config_or.ok()) << config_or.status();

    EXPECT_THAT(GetScripts(*config_or), UnorderedElementsAre(kLatin));

    auto latin_covered = GetSegmentIds(*config_or, kLatin.first);
    ASSERT_TRUE(latin_covered.has_value());
    EXPECT_EQ(*latin_covered, CodepointSet({'A', 'B', 'C', 0x0386, 0x0389}));
  }
}

TEST_F(AutoSegmenterConfigTest,
       Roboto_ClosureAwarePrimarySplit_SimplifiedCondition_UnicodeRange) {
  // In Roboto's ccmp lookup, 'i' + {0x0300, 0x0486} triggers dotlessi.
  // Because both 'i' and 0x0300 are in Latin, dotlessi's condition simplifies
  // to s_latin (absorbing s_0486), but AllGlyphInteractingSegments retains
  // s_0486 so closure-aware splitting pulls 0x0486 into Latin while leaving
  // non-interacting Cyrillic codepoints in Cyrillic.
  hb_face_unique_ptr subset_face = Subset(
      face_.get(), {'b', 'c', 'i', 0x0300, 0x0401, 0x0402, 0x0403, 0x0486});
  ASSERT_TRUE(subset_face.get());

  auto config_or = AutoSegmenterConfig::GenerateConfig(
      subset_face.get(), *resolver, "Script_latin", std::nullopt,
      UNICODE_RANGE);
  ASSERT_TRUE(config_or.ok()) << config_or.status();

  EXPECT_THAT(GetScripts(*config_or), UnorderedElementsAre(kLatin, kCyrillic));

  auto latin_covered = GetSegmentIds(*config_or, kLatin.first);
  ASSERT_TRUE(latin_covered.has_value());
  EXPECT_EQ(*latin_covered, CodepointSet({'b', 'c', 'i', 0x0300, 0x0486}));

  auto cyrillic_covered = GetSegmentIds(*config_or, kCyrillic.first);
  ASSERT_TRUE(cyrillic_covered.has_value());
  EXPECT_EQ(*cyrillic_covered, CodepointSet({0x0401, 0x0402, 0x0403}));
}

}  // namespace
}  // namespace ift::config
