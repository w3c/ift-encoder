#ifndef COMMON_BROTLI_BINARY_DIFF_H_
#define COMMON_BROTLI_BINARY_DIFF_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "brotli/brotli_arena.h"
#include "ift/common/binary_diff.h"
#include "ift/common/font_data.h"

namespace ift::common {

// Computes a binary diff using brotli compression
// with a shared dictionary.
class BrotliBinaryDiff : public BinaryDiff {
 public:
  BrotliBinaryDiff() : quality_(9) {}
  BrotliBinaryDiff(unsigned quality) : quality_(quality) {}

  absl::Status Diff(const FontData& font_base, const FontData& font_derived,
                    FontData* patch /* OUT */) override;

  // For use in stitching together a brotli patch.
  absl::Status Diff(const FontData& font_base, ::absl::string_view data,
                    unsigned stream_offset, bool is_last,
                    std::vector<uint8_t>& sink);

  const brotli::BrotliArena& arena() const { return arena_; }

 private:
  const unsigned quality_;
  brotli::BrotliArena arena_;
  uint64_t total_input_bytes_ = 0;
  uint64_t total_dict_bytes_ = 0;
  uint64_t total_calls_ = 0;
  double total_time_ = 0;
};

}  // namespace ift::common

#endif  // COMMON_BROTLI_BINARY_DIFF_H_
