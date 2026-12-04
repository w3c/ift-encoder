#include "ift/config/config_compiler.h"

#include <cstdint>
#include <vector>

#include "gtest/gtest.h"
#include "ift/common/int_set.h"
#include "ift/config/segmentation_plan.pb.h"
#include "ift/encoder/compiler.h"
#include "ift/encoder/unicode_range_compiler.h"

using ift::common::IntSet;
using ift::encoder::Compiler;
using ift::encoder::UnicodeRangeCompiler;

namespace ift::config {

TEST(ConfigCompilerTest, ConfigureOverrideUrlTemplatePrefix) {
  Compiler compiler;
  SegmentationPlan plan;
  std::string prefix_str = "https://example.com/";
  plan.mutable_advanced_settings()->set_override_url_template_prefix(
      prefix_str);

  absl::Status status = ConfigCompiler::Configure(plan, compiler);
  ASSERT_TRUE(status.ok()) << status;

  std::vector<uint8_t> expected(prefix_str.begin(), prefix_str.end());
  EXPECT_EQ(compiler.override_url_template_prefix(), expected);
}

TEST(ConfigCompilerTest, ConfigureMaxDepth) {
  Compiler compiler;
  SegmentationPlan plan;
  plan.set_max_depth(3);

  absl::Status status = ConfigCompiler::Configure(plan, compiler);
  ASSERT_TRUE(status.ok()) << status;

  EXPECT_EQ(compiler.max_depth(), 3);
}

TEST(ConfigCompilerTest, ConfigureIncludeAllSegmentPatches) {
  Compiler compiler;
  SegmentationPlan plan;
  plan.set_include_all_segment_patches(true);

  absl::Status status = ConfigCompiler::Configure(plan, compiler);
  ASSERT_TRUE(status.ok()) << status;

  EXPECT_TRUE(compiler.include_all_segment_patches());
}

TEST(ConfigCompilerTest, ConfigureSubsetterSettings_Unset) {
  Compiler compiler;
  UnicodeRangeCompiler unicode_range_compiler;
  SegmentationPlan plan;

  absl::Status status = ConfigCompiler::Configure(plan, compiler);
  ASSERT_TRUE(status.ok()) << status;
  status = ConfigCompiler::Configure(plan, unicode_range_compiler);
  ASSERT_TRUE(status.ok()) << status;

  EXPECT_TRUE(compiler.subsetter_settings().retained_name_ids.empty());
  EXPECT_TRUE(
      unicode_range_compiler.subsetter_settings().retained_name_ids.empty());
}

TEST(ConfigCompilerTest, ConfigureSubsetterSettings_RetainedNameIds) {
  Compiler compiler;
  UnicodeRangeCompiler unicode_range_compiler;
  SegmentationPlan plan;
  for (uint32_t name_id : {0, 1, 2, 13, 65535}) {
    plan.mutable_subsetter_settings()->add_retained_name_ids(name_id);
  }

  absl::Status status = ConfigCompiler::Configure(plan, compiler);
  ASSERT_TRUE(status.ok()) << status;
  status = ConfigCompiler::Configure(plan, unicode_range_compiler);
  ASSERT_TRUE(status.ok()) << status;

  IntSet expected{0, 1, 2, 13, 65535};
  EXPECT_EQ(compiler.subsetter_settings().retained_name_ids, expected);
  EXPECT_EQ(unicode_range_compiler.subsetter_settings().retained_name_ids,
            expected);
}

TEST(ConfigCompilerTest, ConfigureSubsetterSettings_NameIdOutOfRange) {
  Compiler compiler;
  UnicodeRangeCompiler unicode_range_compiler;
  SegmentationPlan plan;
  plan.mutable_subsetter_settings()->add_retained_name_ids(13);
  plan.mutable_subsetter_settings()->add_retained_name_ids(65536);

  EXPECT_EQ(ConfigCompiler::Configure(plan, compiler).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(ConfigCompiler::Configure(plan, unicode_range_compiler).code(),
            absl::StatusCode::kInvalidArgument);
}

}  // namespace ift::config
