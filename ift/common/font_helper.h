#ifndef COMMON_FONT_HELPER_H_
#define COMMON_FONT_HELPER_H_

#include <cmath>
#include <cstdint>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "hb-subset.h"
#include "hb.h"
#include "ift/common/axis_range.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"

namespace ift::common {

struct CompareTableOffsets {
  hb_blob_unique_ptr face_blob;
  hb_face_unique_ptr face;
  const uint8_t* start = nullptr;
  size_t length = 0;

  CompareTableOffsets(hb_face_t* f) :
    // f may be a face builder face and as a result not be located
    // in contiguous memory. So always materialize it to a blob to ensure
    // it is.
    face_blob(make_hb_blob(hb_face_reference_blob(f))),
    face(make_hb_face(hb_face_create_or_fail(face_blob.get(), 0))) {

    if (!face.get()) {
      return;
    }

    unsigned len = 0;
    start = reinterpret_cast<const uint8_t*>(hb_blob_get_data(face_blob.get(), &len));
    length = len;
  }

  CompareTableOffsets(const CompareTableOffsets& other) :
    face_blob(make_hb_blob(hb_blob_reference(other.face_blob.get()))),
    face(make_hb_face(hb_face_reference(other.face.get()))),
    start(other.start),
    length(other.length)
  {}

  size_t table_offset(hb_tag_t tag) const;

  bool operator()(hb_tag_t a, hb_tag_t b) const {
    return table_offset(a) < table_offset(b);
  }
};

class FontHelper {
 public:
  constexpr static hb_tag_t kIFT = HB_TAG('I', 'F', 'T', ' ');
  constexpr static hb_tag_t kIFTX = HB_TAG('I', 'F', 'T', 'X');
  constexpr static hb_tag_t kLoca = HB_TAG('l', 'o', 'c', 'a');
  constexpr static hb_tag_t kGlyf = HB_TAG('g', 'l', 'y', 'f');
  constexpr static hb_tag_t kHead = HB_TAG('h', 'e', 'a', 'd');
  constexpr static hb_tag_t kGvar = HB_TAG('g', 'v', 'a', 'r');
  constexpr static hb_tag_t kCFF = HB_TAG('C', 'F', 'F', ' ');
  constexpr static hb_tag_t kCFF2 = HB_TAG('C', 'F', 'F', '2');
  constexpr static hb_tag_t kGSUB = HB_TAG('G', 'S', 'U', 'B');
  constexpr static hb_tag_t kGPOS = HB_TAG('G', 'P', 'O', 'S');
  constexpr static hb_tag_t kCmap = HB_TAG('c', 'm', 'a', 'p');
  constexpr static hb_tag_t kCOLR = HB_TAG('C', 'O', 'L', 'R');
  constexpr static hb_tag_t kMATH = HB_TAG('M', 'A', 'T', 'H');

  template <typename int_type_t>
  static bool WillIntOverflow(int64_t value) {
    int_type_t cast = (int_type_t)value;
    return ((int64_t)cast) != value;
  }

  static bool WillFixedOverflow(float value) {
    constexpr float shift = (float)(1 << 16);
    int64_t int_value = roundf(value * shift);
    return WillIntOverflow<int32_t>(int_value);
  }

  static void WriteFixed(float value, std::string& out) {
    constexpr float shift = (float)(1 << 16);
    int32_t i = roundf(value * shift);
    WriteInt32(i, out);
  }

  static void WriteUInt32(uint32_t value, std::string& out) {
    WriteInt<32>(value, out);
  }

  static void WriteInt32(int32_t value, std::string& out) {
    WriteInt<32>(value, out);
  }

  static void WriteUInt24(uint32_t value, std::string& out) {
    WriteInt<24>(value, out);
  }

  static void WriteUInt16(uint16_t value, std::string& out) {
    WriteInt<16>(value, out);
  }

  static void WriteInt16(int16_t value, std::string& out) {
    WriteInt<16>(value, out);
  }

  static void WriteInt24(int32_t value, std::string& out) {
    WriteInt<24>(value, out);
  }

  static void WriteUInt8(uint8_t value, std::string& out) {
    WriteInt<8>(value, out);
  }

  static absl::StatusOr<float> ReadFixed(absl::string_view value) {
    auto i = ReadInt32(value);
    if (!i.ok()) {
      return i.status();
    }

    constexpr float shift = (float)(1 << 16);
    return *i / shift;
  }

  static absl::StatusOr<uint32_t> ReadUInt32(absl::string_view value) {
    return ReadInt<32, uint32_t>(value);
  }

  static absl::StatusOr<int32_t> ReadInt32(absl::string_view value) {
    return ReadInt<32, int32_t>(value);
  }

  static absl::StatusOr<uint32_t> ReadUInt24(absl::string_view value) {
    return ReadInt<24, uint32_t>(value);
  }

  static absl::StatusOr<uint16_t> ReadUInt16(absl::string_view value) {
    return ReadInt<16, uint16_t>(value);
  }

  static absl::StatusOr<int16_t> ReadInt16(absl::string_view value) {
    return ReadInt<16, int16_t>(value);
  }

  static absl::StatusOr<uint8_t> ReadUInt8(absl::string_view value) {
    return ReadInt<8, uint8_t>(value);
  }

  static absl::StatusOr<bool> HasLongLoca(const hb_face_t* face);
  static bool HasWideGvar(const hb_face_t* face);

  static absl::StatusOr<absl::string_view> GlyfData(const hb_face_t* face,
                                                    uint32_t gid);

  static absl::StatusOr<absl::string_view> GvarData(const hb_face_t* face,
                                                    uint32_t gid);

  static FontData CffData(hb_face_t* face, uint32_t gid);

  static FontData Cff2Data(hb_face_t* face, uint32_t gid);

  // Counts up the total size of all glyph data (gvar, glyf, cff, cff2)
  // for the provided set of gids.
  static absl::StatusOr<uint32_t> TotalGlyphData(hb_face_t* face,
                                                 const GlyphSet& gids);

  // Returns the uncompressed glyph outline data size in bytes (summed across
  // glyf, gvar, CFF, and CFF2 tables present in face) for every gid in
  // [0, hb_face_get_glyph_count(face)).
  static absl::StatusOr<std::vector<uint32_t>> GlyphDataSizes(hb_face_t* face);

  // Returns the subset of gids whose data in all glyph-keyed outline tables
  // (glyf, gvar, CFF, CFF2) present in face is empty (0 bytes).
  static absl::StatusOr<GlyphSet> EmptyGlyphs(hb_face_t* face,
                                              const GlyphSet& gids);

  static absl::Status Cff2GetCharstrings(hb_face_t* face,
                                         FontData& non_charstrings,
                                         FontData& charstrings);

  static absl::StatusOr<std::optional<uint32_t>> CffCharStringsOffset(
      hb_face_t* face);

  static absl::StatusOr<std::optional<uint32_t>> Cff2CharStringsOffset(
      hb_face_t* face);

  static absl::StatusOr<uint32_t> GvarSharedTupleCount(const hb_face_t* face);

  static absl::StatusOr<absl::string_view> Loca(const hb_face_t* face) {
    auto result = FontHelper::TableData(face, kLoca).str();
    if (result.empty()) {
      return absl::NotFoundError("loca table was not found.");
    }
    return result;
  }

  static FontData TableData(const hb_face_t* face, hb_tag_t tag) {
    hb_blob_t* blob = hb_face_reference_table(face, tag);
    FontData result(blob);
    hb_blob_destroy(blob);
    return result;
  }

  static FontData BuildFont(
      const absl::flat_hash_map<hb_tag_t, std::string> tables) {
    hb_face_t* builder = hb_face_builder_create();
    for (const auto& e : tables) {
      hb_blob_t* blob =
          hb_blob_create(e.second.data(), e.second.size(),
                         HB_MEMORY_MODE_READONLY, nullptr, nullptr);
      hb_face_builder_add_table(builder, e.first, blob);
      hb_blob_destroy(blob);
    }

    hb_blob_t* blob = hb_face_reference_blob(builder);
    FontData result(blob);
    hb_blob_destroy(blob);
    hb_face_destroy(builder);
    return result;
  }

  static absl::flat_hash_map<uint32_t, CodepointSet> GidToUnicodeMap(
      hb_face_t* face);

  static CodepointSet GidsToUnicodes(hb_face_t* face, const GlyphSet& gids);

  static CodepointSet ToCodepointsSet(hb_face_t* face);

  static absl::flat_hash_set<hb_tag_t> GetTags(hb_face_t* face);
  static std::vector<hb_tag_t> GetOrderedTags(hb_face_t* face);

  static absl::btree_set<hb_tag_t> GetFeatureTags(hb_face_t* face);
  static absl::btree_set<hb_tag_t> GetNonDefaultFeatureTags(hb_face_t* face);

  static absl::StatusOr<absl::flat_hash_map<hb_tag_t, AxisRange>>
  GetDesignSpace(hb_face_t* face);

  static std::vector<std::string> ToStrings(const std::vector<hb_tag_t>& input);
  static std::vector<std::string> ToStrings(
      const absl::btree_set<hb_tag_t>& input);
  static std::string ToString(hb_tag_t tag);
  static hb_tag_t ToTag(const std::string& tag);

  static absl::StatusOr<hb_codepoint_t> GetNominalGlyph(
      hb_face_t* face, hb_codepoint_t codepoint) {
    hb_font_unique_ptr font = make_hb_font(hb_font_create(face));
    hb_codepoint_t gid = 0;
    if (!hb_font_get_nominal_glyph(font.get(), codepoint, &gid)) {
      return absl::NotFoundError(
          absl::StrCat("No nominal glyph for codepoint: ", codepoint));
    }
    return gid;
  }

  // Passes face through the subsetter but keeps everything, then reloads it as a new face.
  static absl::StatusOr<hb_face_unique_ptr> Normalize(hb_face_t* face) {
    hb_subset_input_t* input = hb_subset_input_create_or_fail();
    if (!input) {
      return absl::InternalError("FontHelper::Normalize(): Failed to create subset input.");
    }

    hb_subset_input_keep_everything(input);
    hb_face_unique_ptr subset = make_hb_face(hb_subset_or_fail(face, input));
    hb_subset_input_destroy(input);
    if (!subset.get()) {
      return absl::InternalError("FontHelper::Normalize(): Subsetting operation failed.");
    }

    hb_blob_unique_ptr serialized =  make_hb_blob(hb_face_reference_blob(subset.get()));
    return make_hb_face(hb_face_create(serialized.get(), 0));
  }

 private:
  template <int num_bits, typename int_type_t>
  static void WriteInt(int_type_t value, std::string& out) {
    constexpr int num_bytes = num_bits / 8;
    int shift = num_bits - 8;
    for (int i = 0; i < num_bytes; i++) {
      out.push_back(
          (uint8_t)((int_type_t)(value >> shift) & (int_type_t)0x000000FFu));
      shift -= 8;
    }
  }

  template <unsigned num_bits, typename int_type_t>
  static absl::StatusOr<int_type_t> ReadInt(absl::string_view value) {
    unsigned num_bytes = num_bits / 8;
    if (value.size() < num_bytes) {
      return absl::InvalidArgumentError(
          absl::StrCat("Need at least ", num_bytes));
    }

    const uint8_t* bytes = (const uint8_t*)value.data();
    unsigned shift = num_bits - 8;
    int_type_t result = 0;
    for (unsigned i = 0; i < num_bytes; i++) {
      result += (((int_type_t)bytes[i]) << shift);
      shift -= 8;
    }

    return result;
  }
};

}  // namespace ift::common

#endif  // COMMON_FONT_HELPER_H_