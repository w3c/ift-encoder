#include "ift/encoder/estimated_patch_size_cache.h"

#include <cstdint>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "hb.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"

using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_blob_unique_ptr;
using ift::common::hb_face_unique_ptr;
using ift::common::make_hb_blob;
using ift::common::make_hb_face;

namespace ift::encoder {

class EstimatedPatchSizeCacheTest : public ::testing::Test {
 protected:
  EstimatedPatchSizeCacheTest() : roboto(make_hb_face(nullptr)) {
    auto loader = ift::common::TestFontLoader::Default().value();
    auto blob = loader->LoadFontData("ift/common/testdata/Roboto-Regular.ttf")
                    .value()
                    .blob();
    roboto = make_hb_face(hb_face_create(blob.get(), 0));
  }

  double CompressionRatio(GlyphSet gids, double expected_compression_ratio) {
    uint32_t raw_outline_size = *FontHelper::TotalGlyphData(roboto.get(), gids);
    double fixed_size = 1 + 7 * 4;  // header
    fixed_size += (double)(5 + gids.size() * 2 + 4 + (gids.size() + 1) * 4) *
                  expected_compression_ratio;  // glyph patches header
    auto estimated = *EstimatedPatchSizeCache::New(roboto.get());
    uint32_t compressed_size = *estimated->GetPatchSize(gids);
    return (double)(compressed_size - fixed_size) / (double)raw_outline_size;
  }

  hb_face_unique_ptr roboto;
};

TEST_F(EstimatedPatchSizeCacheTest, PatchSize) {
  // There should be a consistent compression ratio between patches.
  ASSERT_NEAR(this->CompressionRatio(GlyphSet{44, 47, 49}, 0.457), 0.46, 0.01);
  ASSERT_NEAR(CompressionRatio(GlyphSet{45, 48, 50, 51, 52, 53}, 0.457), 0.46,
              0.01);
}

TEST_F(EstimatedPatchSizeCacheTest, ExactFormulaAndBoundsCheck) {
  double ratio = 0.5;
  auto cache = *EstimatedPatchSizeCache::New(roboto.get(), ratio);

  // Roboto-Regular.ttf has 1 outline table (glyf).
  constexpr uint32_t kHeaderSize = 1 + 7 * 4;
  uint32_t expected_empty =
      kHeaderSize + static_cast<uint32_t>((5 + 4 + 4) * ratio);
  auto empty_size = cache->GetPatchSize(GlyphSet{});
  ASSERT_TRUE(empty_size.ok()) << empty_size.status();
  EXPECT_EQ(*empty_size, expected_empty);

  GlyphSet small_gids{44, 47, 49};
  uint32_t raw_small = *FontHelper::TotalGlyphData(roboto.get(), small_gids);
  uint32_t expected_small =
      kHeaderSize +
      static_cast<uint32_t>((5 + small_gids.size() * 2 + 4 +
                             4 * (small_gids.size() + 1) + raw_small) *
                            ratio);
  auto small_size = cache->GetPatchSize(small_gids);
  ASSERT_TRUE(small_size.ok()) << small_size.status();
  EXPECT_EQ(*small_size, expected_small);

  // >255 gids uses 3-byte gid width.
  GlyphSet large_gids;
  large_gids.insert_range(1, 260);
  uint32_t raw_large = *FontHelper::TotalGlyphData(roboto.get(), large_gids);
  uint32_t expected_large =
      kHeaderSize +
      static_cast<uint32_t>((5 + large_gids.size() * 3 + 4 +
                             4 * (large_gids.size() + 1) + raw_large) *
                            ratio);
  auto large_size = cache->GetPatchSize(large_gids);
  ASSERT_TRUE(large_size.ok()) << large_size.status();
  EXPECT_EQ(*large_size, expected_large);

  uint32_t oob_gid = hb_face_get_glyph_count(roboto.get());
  auto oob_size = cache->GetPatchSize(GlyphSet{oob_gid});
  EXPECT_TRUE(absl::IsNotFound(oob_size.status())) << oob_size.status();
}

}  // namespace ift::encoder