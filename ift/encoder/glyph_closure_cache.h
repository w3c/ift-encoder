#ifndef IFT_ENCODER_GLYPH_CLOSURE_CACHE_H_
#define IFT_ENCODER_GLYPH_CLOSURE_CACHE_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "ift/common/data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"
#include "ift/common/lru_cache.h"
#include "ift/dep_graph/unicode_edges.h"
#include "ift/encoder/subset_definition.h"

namespace ift::encoder {

constexpr size_t GLYPH_CLOSURE_CACHE_SIZE = 2000;

class RequestedSegmentationInformation;

/*
 * A cache of the results of glyph closure on a specific font face.
 */
class GlyphClosureCache {
 public:
  static absl::StatusOr<std::unique_ptr<GlyphClosureCache>> Create(
      hb_face_t* face, const ift::common::DataFileResolver& resolver,
      size_t max_cache_size = GLYPH_CLOSURE_CACHE_SIZE);

 private:
  GlyphClosureCache(hb_face_t* original_face,
                    common::hb_face_unique_ptr preprocessed_face,
                    dep_graph::UnicodeEdges unicode_edges,
                    size_t max_cache_size);

 public:
  absl::StatusOr<ift::common::GlyphSet> GlyphClosure(
      const SubsetDefinition& segment);

  absl::StatusOr<ift::common::GlyphSet> SegmentClosure(
      const RequestedSegmentationInformation* segmentation_info,
      const ift::common::SegmentSet& segments);

  common::CodepointSet CodepointsForGlyphs(
      const common::GlyphSet& glyphs) const;

  // Checks if a disjunction accross segments satisifies the closure require for
  // glyphs, returns true if there are potential additional conditions beyond
  // segments that may activate glyphs.
  absl::StatusOr<bool> HasAdditionalConditions(
      const RequestedSegmentationInformation* segmentation_info,
      const ift::common::SegmentSet& segments,
      const ift::common::GlyphSet& glyphs);

  absl::StatusOr<SubsetDefinition> ExpandClosure(
      const SubsetDefinition& definition);

  uint64_t CacheHits() const { return glyph_closure_cache_hit_; }
  uint64_t CacheMisses() const { return glyph_closure_cache_miss_; }
  size_t CacheSize() const { return glyph_closure_cache_.size(); }

  hb_face_t* Face() { return preprocessed_face_.get(); }
  hb_face_t* OriginalFace() const { return original_face_.get(); }

 private:
  common::CodepointSet UnicodeClosure(const common::CodepointSet& unicodes,
                                      common::GlyphSet& uvs_glyphs) const;

  ift::common::hb_face_unique_ptr original_face_;
  ift::common::hb_face_unique_ptr preprocessed_face_;
  ift::common::LruCache<SubsetDefinition, ift::common::GlyphSet>
      glyph_closure_cache_;
  uint64_t glyph_closure_cache_hit_ = 0;
  uint64_t glyph_closure_cache_miss_ = 0;
  dep_graph::UnicodeEdges unicode_edges_;
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_GLYPH_CLOSURE_CACHE_H_