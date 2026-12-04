#ifndef IFT_ENCODER_PATCH_SIZE_CACHE_H_
#define IFT_ENCODER_PATCH_SIZE_CACHE_H_

#include <cstddef>
#include <cstdint>

#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"
#include "ift/common/lru_cache.h"
#include "ift/common/try.h"
#include "ift/glyph_keyed_diff.h"

namespace ift::encoder {

constexpr size_t PATCH_SIZE_CACHE_SIZE = 50000;

// Interface for a cache that stores the estimated size of patches.
class PatchSizeCache {
 public:
  virtual ~PatchSizeCache() = default;
  virtual absl::StatusOr<uint32_t> GetPatchSize(
      const ift::common::GlyphSet& gids) = 0;
  virtual void LogBrotliCallCount() const = 0;
};

// Computes estimated sizes of patches (based on the contained glyphs),
// caches the result.
class PatchSizeCacheImpl : public PatchSizeCache {
 public:
  explicit PatchSizeCacheImpl(hb_face_t* original_face, uint32_t brotli_quality,
                              size_t max_cache_size = PATCH_SIZE_CACHE_SIZE)
      : font_data_(original_face),
        id_(),
        differ_(font_data_, id_,
                {ift::common::FontHelper::kGlyf, ift::common::FontHelper::kGvar,
                 ift::common::FontHelper::kCFF, ift::common::FontHelper::kCFF2},
                brotli_quality),
        cache_("patch size", max_cache_size),
        brotli_quality_(brotli_quality) {}

  absl::StatusOr<uint32_t> GetPatchSize(
      const ift::common::GlyphSet& gids) override {
    if (uint32_t* cached = cache_.Find(gids); cached != nullptr) {
      return *cached;
    }

    brotli_call_count_++;
    brotli_call_gids_ += gids.size();
    auto patch_data = TRY(differ_.CreatePatch(gids));
    uint32_t size = patch_data.size();
    cache_.Put(gids, size);
    return size;
  }

  void LogBrotliCallCount() const override {
    VLOG(0) << "Total brotli ops (q" << brotli_quality_
            << ") = " << brotli_call_count_;
    VLOG(0) << "Total glyphs compressed with brotli (q" << brotli_quality_
            << ") = " << brotli_call_gids_;
  }

  uint64_t BrotliCallCount() const { return brotli_call_count_; }
  size_t CacheSize() const { return cache_.size(); }

 private:
  ift::common::FontData font_data_;
  ift::common::CompatId id_;
  GlyphKeyedDiff differ_;
  ift::common::LruCache<ift::common::GlyphSet, uint32_t> cache_;
  uint32_t brotli_quality_;
  uint64_t brotli_call_count_ = 0;
  uint64_t brotli_call_gids_ = 0;
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_PATCH_SIZE_CACHE_H_
