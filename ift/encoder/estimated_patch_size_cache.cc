#include "ift/encoder/estimated_patch_size_cache.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "hb.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/patch_size_cache.h"

using absl::flat_hash_set;
using absl::StatusOr;
using ift::common::FontHelper;
using ift::common::GlyphSet;

namespace ift::encoder {

StatusOr<std::unique_ptr<PatchSizeCache>> EstimatedPatchSizeCache::New(
    hb_face_t* face, double compression_ratio) {
  std::vector<uint32_t> glyph_data_sizes =
      TRY(FontHelper::GlyphDataSizes(face));
  flat_hash_set<hb_tag_t> tags = FontHelper::GetTags(face);
  uint32_t table_count = (tags.contains(FontHelper::kCFF) ? 1 : 0) +
                         (tags.contains(FontHelper::kCFF2) ? 1 : 0) +
                         (tags.contains(FontHelper::kGlyf) ? 1 : 0) +
                         (tags.contains(FontHelper::kGvar) ? 1 : 0);
  return std::unique_ptr<PatchSizeCache>(new EstimatedPatchSizeCache(
      std::move(glyph_data_sizes), table_count, compression_ratio));
}

StatusOr<uint32_t> EstimatedPatchSizeCache::GetPatchSize(const GlyphSet& gids) {
  uint32_t total_glyph_data = 0;
  for (uint32_t gid : gids) {
    if (gid >= glyph_data_sizes_.size()) {
      return absl::NotFoundError(absl::StrCat(
          "Glyph ", gid, " exceeds glyph count ", glyph_data_sizes_.size()));
    }
    total_glyph_data += glyph_data_sizes_[gid];
  }

  uint32_t gid_width = (gids.size() > 255) ? 3 : 2;

  uint32_t header_size = 1 + 7 * 4;
  uint32_t uncompressed_stream_size =
      5 + gids.size() * gid_width +          // glyph ids
      4 * table_count_ +                     // table tags
      4 * (gids.size() * table_count_ + 1);  // data offsets

  uncompressed_stream_size += total_glyph_data;

  return header_size +
         static_cast<uint32_t>(static_cast<double>(uncompressed_stream_size) *
                               compression_ratio_);
}

StatusOr<double> EstimatedPatchSizeCache::EstimateCompressionRatio(
    hb_face_t* original_face) {
  PatchSizeCacheImpl patch_sizes(original_face, 11);

  uint32_t glyph_count = hb_face_get_glyph_count(original_face);
  if (glyph_count == 0) {
    return 0.0;
  }

  GlyphSet gids;
  gids.insert_range(0, glyph_count - 1);

  double uncompressed_size =
      TRY(FontHelper::TotalGlyphData(original_face, gids));
  if (uncompressed_size == 0.0) {
    return 0.0;
  }
  double compressed_size = TRY(patch_sizes.GetPatchSize(gids));

  return compressed_size / uncompressed_size;
}

}  // namespace ift::encoder