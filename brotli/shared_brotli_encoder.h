#ifndef BROTLI_SHARED_BROTLI_ENCODER_H_
#define BROTLI_SHARED_BROTLI_ENCODER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "brotli/brotli_arena.h"
#include "brotli/encode.h"

namespace brotli {

/* A collection of utilities that ease using the existing brotli encoder API.
 * When constructed with a BrotliArena, takes exclusive ownership of the arena
 * for the duration of encoding and returns it via ReleaseArena(). */
class SharedBrotliEncoder {
 public:
  SharedBrotliEncoder() = default;
  explicit SharedBrotliEncoder(BrotliArena&& arena)
      : arena_(std::move(arena)) {}

  SharedBrotliEncoder(const SharedBrotliEncoder&) = delete;
  SharedBrotliEncoder& operator=(const SharedBrotliEncoder&) = delete;
  SharedBrotliEncoder(SharedBrotliEncoder&&) = delete;
  SharedBrotliEncoder& operator=(SharedBrotliEncoder&&) = delete;

  absl::Status PrepareDictionary(absl::Span<const uint8_t> data) {
    if (released_) {
      return absl::FailedPreconditionError(
          "SharedBrotliEncoder arena has already been released.");
    }
    if (state_ != nullptr) {
      return absl::FailedPreconditionError(
          "PrepareDictionary must be called before InitEncoder.");
    }
    if (dictionary_ != nullptr) {
      return absl::FailedPreconditionError(
          "Shared dictionary has already been prepared.");
    }
    if (data.empty()) {
      return absl::OkStatus();
    }

    BrotliArena* arena = arena_ptr();
    brotli_alloc_func alloc_func = arena ? &BrotliArena::Alloc : nullptr;
    brotli_free_func free_func = arena ? &BrotliArena::Free : nullptr;
    dictionary_ = DictionaryPointer(
        BrotliEncoderPrepareDictionary(
            BROTLI_SHARED_DICTIONARY_RAW, data.size(), data.data(),
            BROTLI_MAX_QUALITY, alloc_func, free_func, arena),
        &BrotliEncoderDestroyPreparedDictionary);
    if (!dictionary_) {
      return absl::InternalError("Failed to create the shared dictionary.");
    }
    return absl::OkStatus();
  }

  absl::Status InitEncoder(unsigned quality, size_t font_size,
                           unsigned stream_offset,
                           std::optional<unsigned> window_bits = std::nullopt) {
    if (released_) {
      return absl::FailedPreconditionError(
          "SharedBrotliEncoder arena has already been released.");
    }
    if (state_ != nullptr) {
      return absl::FailedPreconditionError(
          "Encoder has already been initialized.");
    }

    BrotliArena* arena = arena_ptr();
    brotli_alloc_func alloc_func = arena ? &BrotliArena::Alloc : nullptr;
    brotli_free_func free_func = arena ? &BrotliArena::Free : nullptr;
    EncoderStatePointer state(
        BrotliEncoderCreateInstance(alloc_func, free_func, arena),
        &BrotliEncoderDestroyInstance);
    if (!state) {
      return absl::InternalError("Failed to create the encoder.");
    }

    if (!BrotliEncoderSetParameter(state.get(), BROTLI_PARAM_QUALITY,
                                   quality)) {
      LOG(WARNING) << "Failed to set brotli quality.";
      return absl::InternalError("Failed to set brotli quality.");
    }

    if (font_size && !BrotliEncoderSetParameter(
                         state.get(), BROTLI_PARAM_SIZE_HINT, font_size)) {
      LOG(WARNING) << "Failed to set brotli size hint.";
      return absl::InternalError("Failed to set brotli size hint.");
    }

    if (dictionary_ && !BrotliEncoderAttachPreparedDictionary(
                           state.get(), dictionary_.get())) {
      LOG(WARNING) << "Failed to attach dictionary.";
      return absl::InternalError("Failed to attach dictionary.");
    }

    if (!BrotliEncoderSetParameter(state.get(), BROTLI_PARAM_MODE,
                                   BROTLI_MODE_FONT)) {
      LOG(WARNING) << "Failed to set brotli mode.";
      return absl::InternalError("Failed to set brotli mode.");
    }

    if (stream_offset &&
        !BrotliEncoderSetParameter(state.get(), BROTLI_PARAM_STREAM_OFFSET,
                                   stream_offset)) {
      LOG(WARNING) << "Failed to set brotli stream offset.";
      return absl::InternalError("Failed to set brotli stream offset.");
    }

    if (window_bits.has_value() &&
        !BrotliEncoderSetParameter(state.get(), BROTLI_PARAM_LGWIN,
                                   *window_bits)) {
      LOG(WARNING) << "Failed to set brotli window size.";
      return absl::InternalError("Failed to set brotli window size.");
    }

    state_ = std::move(state);
    return absl::OkStatus();
  }

  absl::Status CompressToSink(absl::string_view derived, bool is_last,
                              std::vector<uint8_t>* sink /* OUT */) {
    if (released_) {
      return absl::FailedPreconditionError(
          "SharedBrotliEncoder arena has already been released.");
    }
    if (state_ == nullptr) {
      return absl::FailedPreconditionError(
          "InitEncoder must be called before CompressToSink.");
    }
    if (sink == nullptr) {
      return absl::InvalidArgumentError("Output sink must not be null.");
    }

    const BrotliEncoderOperation final_op =
        is_last ? BROTLI_OPERATION_FINISH : BROTLI_OPERATION_FLUSH;

    unsigned int source_index = 0;
    BrotliEncoderOperation current_op = BROTLI_OPERATION_PROCESS;
    size_t available_in, available_out = 0;
    BROTLI_BOOL result = BROTLI_TRUE;
    while (result && (source_index < derived.size() ||
                      !IsFinished(state_.get(), current_op, is_last))) {
      const absl::string_view sp = derived.substr(source_index);
      available_in = sp.size();
      const uint8_t* next_in =
          available_in ? reinterpret_cast<const uint8_t*>(sp.data()) : nullptr;
      current_op = available_in ? BROTLI_OPERATION_PROCESS : final_op;
      result = BrotliEncoderCompressStream(state_.get(), current_op,
                                           &available_in, &next_in,
                                           &available_out, nullptr, nullptr);
      size_t buffer_size = 0;
      const uint8_t* buffer =
          BrotliEncoderTakeOutput(state_.get(), &buffer_size);
      if (buffer_size > 0) {
        Append(buffer, buffer_size, sink);
      }
      source_index += sp.size() - available_in;
    }

    if (!result) {
      return absl::InternalError("Failed to encode brotli binary patch.");
    }
    return absl::OkStatus();
  }

  std::optional<BrotliArena> ReleaseArena() {
    state_.reset();
    dictionary_.reset();
    released_ = true;
    if (!arena_.has_value()) {
      return std::nullopt;
    }
    arena_->Reset();
    BrotliArena arena = std::move(*arena_);
    arena_.reset();
    return arena;
  }

 private:
  using EncoderStatePointer =
      std::unique_ptr<BrotliEncoderState,
                      decltype(&BrotliEncoderDestroyInstance)>;
  using DictionaryPointer =
      std::unique_ptr<BrotliEncoderPreparedDictionary,
                      decltype(&BrotliEncoderDestroyPreparedDictionary)>;

  BrotliArena* arena_ptr() { return arena_.has_value() ? &*arena_ : nullptr; }

  static void Append(const uint8_t* buffer, size_t buffer_size,
                     std::vector<uint8_t>* sink) {
    sink->insert(sink->end(), buffer, buffer + buffer_size);
  }

  static bool IsFinished(BrotliEncoderState* state,
                         BrotliEncoderOperation current_op, bool is_last) {
    if (current_op == BROTLI_OPERATION_PROCESS) return false;

    if (is_last) return BrotliEncoderIsFinished(state);

    return !BrotliEncoderHasMoreOutput(state);
  }

  std::optional<BrotliArena> arena_;
  DictionaryPointer dictionary_{nullptr, nullptr};
  EncoderStatePointer state_{nullptr, nullptr};
  bool released_ = false;
};

}  // namespace brotli

#endif  // BROTLI_SHARED_BROTLI_ENCODER_H_
