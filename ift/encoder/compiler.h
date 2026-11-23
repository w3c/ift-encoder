#ifndef IFT_ENCODER_COMPILER_H_
#define IFT_ENCODER_COMPILER_H_

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "hb-subset.h"
#include "ift/common/brotli_binary_diff.h"
#include "ift/common/compat_id.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/subsetter_settings.h"
#include "ift/encoder/types.h"
#include "ift/table_keyed_diff.h"

namespace ift::encoder {

/*
 * IFT font compiler.
 *
 * The compiler is configured with a description of a desired segmentation
 * of an IFT font and then compiles an original non IFT font into an
 * IFT font following the configured segmentation.
 */
class Compiler {
 public:
  // TODO(garretrieger): add api to configure brotli quality level (for glyph
  //                     and table keyed). Default to 11 but in tests run
  //                     lower quality.

  Compiler()
      : face_(ift::common::make_hb_face(nullptr))

  {}

  Compiler(const Compiler&) = delete;
  Compiler(Compiler&& other) = delete;
  Compiler& operator=(const Compiler&) = delete;
  Compiler& operator=(Compiler&& other) = delete;

  /*
   * Configures how many graph levels can be reached from each node in the
   * encoded graph. Defaults to 1.
   */
  void SetJumpAhead(uint32_t count) { this->jump_ahead_ = count; }

  /*
   * Configures the maximum depth of the table keyed patch graph.
   * Defaults to 0 (unlimited depth).
   */
  void SetMaxDepth(uint32_t max_depth) { this->max_depth_ = max_depth; }
  uint32_t max_depth() const { return max_depth_; }

  /*
   * If enabled then for jump ahead entries preload lists will be used instead
   * of a single patch which jumps multiple levels.
   */
  void SetUsePrefetchLists(bool value) { this->use_prefetch_lists_ = value; }

  /*
   * If enabled then every node in the table keyed patch graph will include
   * an edge which adds all remaining subsets.
   */
  void SetIncludeAllSegmentPatches(bool value) {
    this->include_all_segment_patches_ = value;
  }
  bool include_all_segment_patches() const {
    return include_all_segment_patches_;
  }

  void SetWoff2Encode(bool value) { this->woff2_encode_ = value; }

  void SetOverrideUrlTemplatePrefix(const std::vector<uint8_t>& prefix) {
    override_url_template_prefix_ = prefix;
  }

  const std::vector<uint8_t>& override_url_template_prefix() const {
    return override_url_template_prefix_;
  }

  /*
   * Configures the font subsetter settings which are applied to the initial
   * font and everything it can be extended to.
   */
  void SetSubsetterSettings(const SubsetterSettings& settings) {
    subsetter_settings_ = settings;
  }

  const SubsetterSettings& subsetter_settings() const {
    return subsetter_settings_;
  }

  /*
   * Adds a segmentation of glyph data.
   *
   * In the generated encoding there will be one glyph keyed patch (containing
   * all data for all of the glyphs in the segment) per segment and unique
   * design space configuration.
   *
   * An id is provided which uniquely identifies this segment and can be used to
   * specify dependencies against this segment.
   */
  absl::Status AddGlyphDataPatch(uint32_t patch_id,
                                 const ift::common::IntSet& gids);

  /*
   * Adds a condition which may trigger the inclusion of a glyph data patch.
   */
  absl::Status AddGlyphDataPatchCondition(proto::PatchMap::Entry condition);

  void SetFace(hb_face_t* face) { face_.reset(hb_face_reference(face)); }

  /*
   * Configure the base subset to cover the provided codepoints, and the set of
   * layout features retained by default in the harfbuzz subsetter.
   */
  template <typename Set>
  absl::Status SetInitSubset(const Set& init_codepoints) {
    if (!init_subset_.Empty()) {
      return absl::FailedPreconditionError("Base subset has already been set.");
    }
    init_subset_.codepoints.insert(init_codepoints.begin(),
                                   init_codepoints.end());
    return absl::OkStatus();
  }

  /*
   * Adds a segment around which the non glyph data in the font will be split.
   */
  template <typename Set>
  void AddNonGlyphDataSegment(const Set& codepoints) {
    SubsetDefinition def;
    def.codepoints.insert(codepoints.begin(), codepoints.end());
    extension_subsets_.push_back(def);
  }

  /*
   * Adds a segment around which the non glyph data in the font will be split.
   */
  void AddNonGlyphDataSegment(const SubsetDefinition& segment) {
    extension_subsets_.push_back(segment);
  }

  /*
   * Marks the provided group offeature tags as optional. In the dependent
   * patch graph it will be possible to add support for the features at any
   * node via a patch. Once enabled data for all codepoints and those features
   * will always be available.
   */
  void AddFeatureGroupSegment(const absl::btree_set<hb_tag_t>& feature_tag);

  void AddDesignSpaceSegment(const design_space_t& space);

  struct Encoding {
    ift::common::FontData init_font;
    absl::flat_hash_map<std::string, ift::common::FontData> patches;
  };

  /*
   * Create an IFT encoded version of 'font' that initially supports
   * the configured init subset but can be extended via patches to support any
   * combination of of extension subsets.
   *
   * Returns: the IFT encoded initial font. Patches() will be populated with the
   * set of associated patch files.
   */
  absl::StatusOr<Encoding> Compile() const;

  static absl::StatusOr<ift::common::FontData> RoundTripWoff2(
      absl::string_view font, bool glyf_transform = true);

  /*
   * Cuts the initial font subset in mixed mode using `init_subset` (closured
   * via hb_subset for non-outline tables) and `init_glyphs` (without layout
   * or cmap closure for outline tables: glyf/loca, gvar, CFF, CFF2).
   */
  static absl::StatusOr<ift::common::FontData> CutMixedModeInitSubset(
      hb_face_t* face, const SubsetDefinition& init_subset,
      const ift::common::GlyphSet& init_glyphs);

  absl::Status SetInitSubsetFromDef(const SubsetDefinition& init_subset) {
    if (!init_subset_.Empty()) {
      return absl::FailedPreconditionError("Base subset has already been set.");
    }
    init_subset_ = init_subset;
    return absl::OkStatus();
  }

  /*
   * Configures the explicit set of glyph outlines to include in the initial
   * font's glyph-keyed tables (glyf/loca, gvar, CFF, CFF2) in mixed mode,
   * without layout or cmap closure. When unset, mixed mode falls back to the
   * glyph closure of the initial subset definition.
   */
  absl::Status SetInitGlyphs(const ift::common::GlyphSet& init_glyphs);
  const std::optional<ift::common::GlyphSet>& init_glyphs() const {
    return init_glyphs_;
  }

  struct Jump {
    Jump(SubsetDefinition start_, SubsetDefinition end_)
        : start(start_), end(end_) {}

    SubsetDefinition start;
    SubsetDefinition end;

    bool operator==(const Jump& other) const {
      return start == other.start && end == other.end;
    }

    template <typename H>
    friend H AbslHashValue(H h, const Jump& s) {
      return H::combine(std::move(h), s.start, s.end);
    }
  };

  /*
   * An edge in an IFT patch graph, traversing this edge adds one or more
   * subsets to the font.
   */
  class Edge {
   public:
    Edge(std::initializer_list<SubsetDefinition> values) : subsets_(values) {
      for (const auto& s : subsets_) {
        combined_.Union(s);
      }
    }

    explicit Edge(const SubsetDefinition& value)
        : subsets_({value}), combined_(value) {}

    void Add(const SubsetDefinition& s) {
      subsets_.insert(subsets_.begin(), s);
      combined_.Union(s);
    }

    bool operator==(const Edge& other) const {
      return subsets_ == other.subsets_;
    }

    // Returns the total effective subset definition added by this edge.
    const SubsetDefinition& Combined() const { return combined_; }

    bool ChangesDesignSpace(const SubsetDefinition& base) const {
      SubsetDefinition combined_and_base = Combined();
      combined_and_base.Union(base);
      return combined_and_base.design_space != base.design_space;
    }

    std::vector<Jump> Jumps(const SubsetDefinition& base,
                            bool use_prefetch_lists) const {
      std::vector<Jump> result;
      if (!use_prefetch_lists) {
        SubsetDefinition next = base;
        next.Union(Combined());
        if (next == base) {
          // Base does not need to be extended further
          return result;
        }
        result.push_back(Jump(base, next));
      } else {
        SubsetDefinition current_base = base;
        for (const auto& s : subsets_) {
          SubsetDefinition next = current_base;
          next.Union(s);

          if (!(next == current_base)) {
            result.push_back(Jump(current_base, next));
            current_base = next;
          }
        }
      }
      return result;
    }

    const std::vector<SubsetDefinition>& Subsets() const { return subsets_; }

   private:
    std::vector<SubsetDefinition> subsets_;
    SubsetDefinition combined_;
  };

  std::vector<Edge> OutgoingEdges(const SubsetDefinition& base,
                                  uint32_t choose) const;

 private:
  struct ProcessingContext;
  struct CompileResult {
    ift::common::FontData font_data;
    ift::common::CompatId table_keyed_compat_id;
    ift::common::CompatId glyph_keyed_compat_id;
    std::vector<uint8_t> glyph_keyed_url_template;

    void shallow_copy(const CompileResult& other) {
      font_data.shallow_copy(other.font_data);
      table_keyed_compat_id = other.table_keyed_compat_id;
      glyph_keyed_compat_id = other.glyph_keyed_compat_id;
      glyph_keyed_url_template = other.glyph_keyed_url_template;
    }
  };

  // Returns the font subset which would be reach if all segments where added to
  // the font.
  absl::StatusOr<ift::common::FontData> FullyExpandedSubset(
      const ProcessingContext& context) const;

  static void AppendLiteralToTemplate(absl::string_view value,
                                      std::vector<uint8_t>& out) {
    out.push_back(value.length());
    out.insert(out.end(), value.begin(), value.end());
  }

  std::vector<uint8_t> UrlTemplate(uint32_t patch_set_id) const {
    constexpr uint8_t insert_id_op_code = 128;

    std::vector<uint8_t> out;
    if (!override_url_template_prefix_.empty()) {
      out = override_url_template_prefix_;
    } else {
      out.push_back(insert_id_op_code);
    }

    if (patch_set_id == 0) {
      // patch_set_id 0 is always used for table keyed patches
      AppendLiteralToTemplate(".ift_tk", out);
      return out;
    }

    // All other ids are for glyph keyed.
    AppendLiteralToTemplate(absl::StrCat(".", patch_set_id, ".ift_gk"), out);
    return out;
  }

  /*
   * Create an IFT encoded version of 'font' that initially supports
   * 'base_subset' but can be extended via patches to support any combination of
   * 'subsets'.
   *
   * Returns: the IFT encoded initial font. Patches() will be populated with the
   * set of associated patch files.
   */
  absl::StatusOr<CompileResult> Compile(ProcessingContext& context,
                                        const SubsetDefinition& base_subset,
                                        bool is_root = true) const;

  /*
   * Returns true if this encoding will contain both glyph keyed and table keyed
   * patches.
   */
  bool IsMixedMode() const {
    return !glyph_data_patches_.empty() || force_mixed_mode_;
  }

  absl::Status EnsureGlyphKeyedPatchesPopulated(
      ProcessingContext& context, const design_space_t& design_space,
      std::vector<uint8_t>& url_template,
      ift::common::CompatId& compat_id) const;

  absl::Status PopulateGlyphKeyedPatchMap(
      ift::proto::PatchMap& patch_map) const;

  std::vector<ActivationCondition> EdgesToActivationConditions(
      ProcessingContext& context, const SubsetDefinition& node_subset,
      absl::Span<const Compiler::Edge> edges, proto::PatchEncoding encoding,
      absl::flat_hash_map<segment_index_t, SubsetDefinition>& segments) const;

  absl::StatusOr<std::vector<std::pair<size_t, uint64_t>>> EstimateEdgeSizes(
      ProcessingContext& context, const SubsetDefinition& base_subset,
      const ift::common::FontData& base_font_data,
      const ift::common::CompatId& table_keyed_compat_id,
      const std::vector<uint8_t>& glyph_keyed_url_template,
      absl::Span<const Compiler::Edge> edges) const;

  absl::Status PopulateTableKeyedPatchMap(
      ProcessingContext& context, const SubsetDefinition& base_subset,
      const ift::common::FontData& base_font_data,
      const ift::common::CompatId& table_keyed_compat_id,
      const std::vector<uint8_t>& glyph_keyed_url_template,
      const std::vector<Compiler::Edge>& edges, proto::PatchEncoding encoding,
      proto::PatchMap& table_keyed_patch_map) const;

  absl::StatusOr<hb_subset_plan_t*> CreateSubsetPlan(
      const ProcessingContext& context, hb_face_t* font,
      const SubsetDefinition& def) const;

  absl::StatusOr<ift::common::hb_face_unique_ptr> CutSubsetFaceBuilder(
      const ProcessingContext& context, hb_face_t* font,
      const SubsetDefinition& def) const;

  absl::StatusOr<ift::common::hb_face_unique_ptr> CutOutlineSubsetFaceBuilder(
      const ProcessingContext& context, hb_face_t* font,
      const ift::common::GlyphSet& gids,
      const design_space_t& design_space) const;

  absl::StatusOr<ift::common::FontData> GenerateBaseGvar(
      const ProcessingContext& context, hb_face_t* font,
      const design_space_t& design_space) const;

  absl::StatusOr<ift::common::FontData> GenerateBaseCff2(
      const ProcessingContext& context, hb_face_t* font,
      const design_space_t& design_space) const;

  void SetMixedModeSubsettingFlagsIfNeeded(const ProcessingContext& context,
                                           hb_subset_input_t* input) const;

  absl::StatusOr<ift::common::FontData> CutSubset(
      const ProcessingContext& context, hb_face_t* font,
      const SubsetDefinition& def, bool generate_glyph_keyed_bases) const;

  absl::StatusOr<ift::common::FontData> Instance(
      const ProcessingContext& context, hb_face_t* font,
      const design_space_t& design_space) const;

  absl::StatusOr<std::unique_ptr<const ift::common::BinaryDiff>>
  GetTentativeDifferFor(ProcessingContext& context,
                        ift::common::CompatId compat_id,
                        bool replace_url_template) const;

  absl::StatusOr<std::unique_ptr<const ift::common::BinaryDiff>> GetDifferFor(
      ProcessingContext& context, ift::common::CompatId compat_id,
      bool replace_url_template) const;

  ift::TableKeyedDiff* GetTableKeyedDifferFor(ProcessingContext& context,
                                              ift::common::CompatId compat_id,
                                              bool replace_url_template,
                                              bool exclude_ift) const;

  bool AllocatePatchSet(ProcessingContext& context,
                        const design_space_t& design_space,
                        std::vector<uint8_t>& url_template,
                        ift::common::CompatId& compat_id) const;

  std::vector<SubsetDefinition> RemainingSubsets(
      const SubsetDefinition& node_subset) const;
  SubsetDefinition RemainingSubsetDefinition(
      const SubsetDefinition& node_subset) const;
  std::vector<Edge> OutgoingEdgesWithMaxDepth(
      const ProcessingContext& context,
      const SubsetDefinition& node_subset) const;

  absl::Status ValidateGlyphsInFace(const ift::common::IntSet& gids,
                                    absl::string_view label) const;

  ift::common::hb_face_unique_ptr face_;
  absl::btree_map<uint32_t, ift::common::IntSet> glyph_data_patches_;
  std::vector<proto::PatchMap::Entry> glyph_patch_conditions_;

  SubsetDefinition init_subset_;
  std::optional<ift::common::GlyphSet> init_glyphs_;
  std::vector<SubsetDefinition> extension_subsets_;
  uint32_t jump_ahead_ = 1;
  uint32_t max_depth_ = 0;
  uint32_t next_id_ = 0;
  bool use_prefetch_lists_ = false;
  bool include_all_segment_patches_ = false;
  bool woff2_encode_ = false;
  bool force_mixed_mode_ = false;
  std::vector<uint8_t> override_url_template_prefix_;
  SubsetterSettings subsetter_settings_;

  struct ProcessingContext {
    ProcessingContext(uint32_t next_id)
        : gen_(),
          random_values_(0, std::numeric_limits<uint32_t>::max()),
          next_id_(next_id) {}

    std::mt19937 gen_;
    std::uniform_int_distribution<uint32_t> random_values_;

    ift::common::FontData fully_expanded_subset_;
    bool force_long_loca_and_gvar_ = false;

    size_t initial_remaining_subsets_count_ = 0;
    uint32_t next_id_ = 0;
    uint32_t next_patch_set_id_ =
        1;  // id 0 is reserved for table keyed patches.
    absl::flat_hash_map<design_space_t, std::vector<uint8_t>>
        patch_set_url_templates_;
    absl::flat_hash_map<design_space_t, ift::common::CompatId>
        glyph_keyed_compat_ids_;

    absl::flat_hash_map<SubsetDefinition, CompileResult> built_subsets_;
    absl::flat_hash_map<std::string, ift::common::FontData> patches_;
    absl::flat_hash_map<Jump, uint32_t> table_keyed_patch_id_map_;
    absl::flat_hash_map<Jump, uint64_t> estimated_patch_sizes_;
    ift::common::IntSet built_table_keyed_patches_;
    ift::TableDiffCache table_diff_cache_;
    ift::common::BrotliBinaryDiff binary_diff_{11};

    SubsetDefinition init_subset_;

    ift::common::CompatId GenerateCompatId();
  };
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_COMPILER_H_
