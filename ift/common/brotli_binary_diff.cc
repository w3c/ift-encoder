#include "ift/common/brotli_binary_diff.h"

#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "brotli/shared_brotli_encoder.h"
#include "ift/common/font_data.h"
#include "ift/common/try.h"

namespace ift::common {

using absl::Status;
using absl::string_view;
using brotli::SharedBrotliEncoder;

Status BrotliBinaryDiff::Diff(const FontData& font_base,
                              const FontData& font_derived,
                              FontData* patch /* OUT */) {
  std::vector<uint8_t> sink;
  size_t base_size = font_base.size();
  size_t derived_size = font_derived.size();
  if (derived_size > base_size) {
    sink.reserve(2 * (derived_size - base_size));
  }

  Status sc = Diff(font_base, font_derived.str(), 0, true, sink);

  if (sc.ok()) {
    // TODO(grieger): eliminate this extra copy (have fontdata take ownership of
    // sink).
    patch->copy(reinterpret_cast<const char*>(sink.data()), sink.size());
  }

  return sc;
}

Status BrotliBinaryDiff::Diff(const FontData& font_base, string_view data,
                              unsigned stream_offset, bool is_last,
                              std::vector<uint8_t>& sink) {
  total_calls_++;
  total_input_bytes_ += data.size();
  total_dict_bytes_ += font_base.size();
  auto start = std::chrono::high_resolution_clock::now();

  SharedBrotliEncoder encoder(std::move(arena_));
  // Ensure the reset arena is returned on scope exit even if an early error
  // occurs during dictionary preparation, encoder setup, or compression.
  struct ArenaReturnGuard {
    SharedBrotliEncoder& encoder;
    brotli::BrotliArena& arena;
    ~ArenaReturnGuard() {
      auto returned = encoder.ReleaseArena();
      if (returned.has_value()) {
        arena = std::move(*returned);
      }
    }
  } return_guard{encoder, arena_};

  // There's a decent amount of overhead in creating a dictionary, even if it's
  // completely empty. So don't set a dictionary unless it's non-empty.
  if (font_base.size() > 0) {
    TRYV(encoder.PrepareDictionary(font_base.span()));
  }

  // Don't give the encoder an estimated size if this is not all the data.
  unsigned data_size = !stream_offset && is_last ? data.size() : 0;
  TRYV(encoder.InitEncoder(quality_, data_size, stream_offset));
  TRYV(encoder.CompressToSink(data, is_last, &sink));

  auto end = std::chrono::high_resolution_clock::now();
  std::chrono::duration<double, std::milli> elapsed = end - start;
  total_time_ += elapsed.count();

  if (total_calls_ % 1000 == 0) {
    VLOG(1) << "BrotliBinaryDiff(q" << quality_ << "): " << total_calls_
            << " ops, " << (total_input_bytes_ / total_calls_)
            << " bytes/call, " << (total_dict_bytes_ / total_calls_)
            << " dict bytes/call, " << (total_time_ / (double)total_calls_)
            << " ms/call.";
  }

  return absl::OkStatus();
}

}  // namespace ift::common
