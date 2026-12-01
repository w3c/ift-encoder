#ifndef IFT_ENCODER_ESTIMATED_PATCH_SIZE_CACHE_H_
#define IFT_ENCODER_ESTIMATED_PATCH_SIZE_CACHE_H_

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/patch_size_cache.h"

namespace ift::encoder {

// Estimates the size of a glyph keyed patch using a fixed compression ratio.
// Does not actually run the brotli compression.
//
// The fixed compression ratio is determined by looking at the compression ratio
// of glyph data in the provided original_face.
class EstimatedPatchSizeCache : public PatchSizeCache {
 public:
  static absl::StatusOr<std::unique_ptr<PatchSizeCache>> New(hb_face_t* face) {
    double compression_ratio = TRY(EstimateCompressionRatio(face));
    return New(face, compression_ratio);
  }

  static absl::StatusOr<std::unique_ptr<PatchSizeCache>> New(
      hb_face_t* face, double compression_ratio);

  absl::StatusOr<uint32_t> GetPatchSize(
      const ift::common::GlyphSet& gids) override;

  void LogBrotliCallCount() const override {}

  double CompressionRatio() const { return compression_ratio_; }

  static absl::StatusOr<double> EstimateCompressionRatio(
      hb_face_t* original_face);

 private:
  EstimatedPatchSizeCache(std::vector<uint32_t> glyph_data_sizes,
                          uint32_t table_count, double compression_ratio)
      : glyph_data_sizes_(std::move(glyph_data_sizes)),
        table_count_(table_count),
        compression_ratio_(compression_ratio) {}

  std::vector<uint32_t> glyph_data_sizes_;
  uint32_t table_count_;
  double compression_ratio_;
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_ESTIMATED_PATCH_SIZE_CACHE_H_
