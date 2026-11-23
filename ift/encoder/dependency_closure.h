#ifndef IFT_ENCODER_DEPENDENCY_CLOSURE_H_
#define IFT_ENCODER_DEPENDENCY_CLOSURE_H_

#include <memory>
#include <optional>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "hb.h"
#include "ift/common/data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"

#include "ift/dep_graph/dependency_graph.h"
#include "ift/dep_graph/node.h"

namespace ift::encoder {

class RequestedSegmentationInformation;

/*
 * Extracts glyph activation conditions and interaction sets using a dependency
 * graph instead of repeated subsetting closure. In some cases may overestimate
 * activation conditions versus real subsetting closure due to reliance on the
 * dependency graph.
 */
class DependencyClosure {
 public:
  static absl::StatusOr<std::unique_ptr<DependencyClosure>> Create(
      const RequestedSegmentationInformation* segmentation_info,
      hb_face_t* face, const ift::common::DataFileResolver& resolver) {
    return CreateInternal(segmentation_info, face, resolver,
                          /*is_immutable=*/false);
  }

  // Alternative to Create() where the DependencyClosure is immutable:
  // Segment definitions cannot be changed after creation.
  //
  // The immutable version drops internal caches used to support mutation and can
  // use significantly less memory as a result. Calling any mutation method
  // (SegmentsMerged, SegmentsReset, SegmentsClearedToInitFont) returns
  // FailedPreconditionError.
  static absl::StatusOr<std::unique_ptr<DependencyClosure>> CreateImmutable(
      const RequestedSegmentationInformation* segmentation_info,
      hb_face_t* face, const ift::common::DataFileResolver& resolver) {
    return CreateInternal(segmentation_info, face, resolver,
                          /*is_immutable=*/true);
  }

  // Extracts the full activations conditions (as specified by the dependency
  // graph) for all glyphs. In some cases may overestimate activation conditions
  // versus real subsetting closure due to reliance on the dependency graph.
  const absl::flat_hash_map<glyph_id_t, ActivationCondition>&
  AllGlyphConditions() const {
    return glyph_condition_cache_;
  }

  // Glyphs in NonClosedInputGlyphs() whose dependency-graph condition
  // evaluated to IsAlwaysTrue() (e.g. due to hb_subset_depend over-
  // approximations on nested or multi-position contextual lookups).
  const common::GlyphSet& AlwaysTrueGlyphs() const {
    return always_true_glyphs_;
  }

  // For each glyph the set of segments that are involved in the glyphs presence.
  // A superset of TriggeringSegments() of the conditions from AllGlyphConditions()
  // will contain segments that are dropped from conditions due to simplification.
  const absl::flat_hash_map<glyph_id_t, common::SegmentSet>&
  AllGlyphInteractingSegments() const {
    return glyph_interacting_segment_cache_;
  }

  common::GlyphSet SegmentsToAffectedGlyphs(
      const common::SegmentSet& segments) const;

  // Returns the set of nodes in which any of segments appear in those nodes conditions.
  absl::flat_hash_set<dep_graph::Node> SegmentsToAffectedNodeConditions(
      const common::SegmentSet& segments) const;

  // Returns the set of nodes that interact in some way with segments, this
  // is a broader set than 'SegmentsToAffectedNodeConditions'. It includes
  // segments that interact with a node, but don't appear in the node's condition
  // due to simplification.
  absl::flat_hash_set<dep_graph::Node> SegmentsToInteractingNode(
      const common::SegmentSet& segments) const;

  const ift::common::SegmentSet& InertSegments() const {
    return inert_segments_;
  }

  // This structure caches information derived from the segmentation info
  // segments. These functions signal that segmentation info segments have
  // changed and recompute the internal cached information.
  absl::Status SegmentsMerged(segment_index_t base_segment,
                              const ift::common::SegmentSet& segments);

  absl::Status SegmentsReset();

  // Releases caches only needed for SegmentsReset(), SegmentsClearedToInitFont(),
  // or non-disjoint updates. Disjoint SegmentsMerged() updates continue to work
  // normally; calling SegmentsReset(), SegmentsClearedToInitFont(), or
  // non-disjoint SegmentsMerged() afterwards returns FailedPreconditionError.
  void ReleaseInitFontCaches();

  absl::Status SegmentsClearedToInitFont(
      const ift::common::SegmentSet& cleared_segments);

  // The collection of SegmentsThatInteractWith(...) methods are used to
  // locate segments that have interactions with unicodes/features/glyphs.
  //
  // Interaction is defined as: given a node n, a segment interacts with
  // n if the segment can influence the presence in the glyph
  // closure of n or any things that depend on n (directly or indirectly).
  //
  // Utilizes the dependency graph to make the determination, so it's possible
  // that the result may be overestimated.
  absl::StatusOr<ift::common::SegmentSet> SegmentsThatInteractWith(
      const common::GlyphSet& glyphs) const;
  absl::StatusOr<ift::common::SegmentSet> SegmentsThatInteractWith(
      const SubsetDefinition& def) const;
  absl::StatusOr<ift::common::SegmentSet> SegmentsThatInteractWith(
      const absl::flat_hash_set<dep_graph::Node> nodes) const;

 private:

  // Extracts the full activations conditions (as specified by the dependency
  // graph) for all graph nodes. In some cases may overestimate activation
  // conditions versus real subsetting closure due to reliance on the dependency
  // graph.
  absl::Status UpdateAllNodeConditions(
      const common::SegmentSet& changed_segments, bool include_init_font);

  absl::StatusOr<absl::flat_hash_set<dep_graph::Node>>
  ReachableNonInitFontNodes(const common::SegmentSet& changed_segments,
                            bool include_init_font) const;

  absl::StatusOr<const absl::flat_hash_map<
      dep_graph::Node, std::vector<dep_graph::EdgeConditionsCnf>>&>
  IncomingEdgesForClosurePhase(
      uint32_t phase, const absl::flat_hash_set<dep_graph::Node>* node_filter);

  absl::StatusOr<absl::flat_hash_set<dep_graph::Node>> ComputeInitFontNodes()
      const;

  ift::common::SegmentSet ComputeInertSegments(
      const absl::flat_hash_map<glyph_id_t, ActivationCondition>& conditions)
      const;

  struct ConditionAndSegments {
    ActivationCondition condition;
    common::SegmentSet interacting_segments;

    bool operator==(const ConditionAndSegments& other) const = default;
    bool operator!=(const ConditionAndSegments& other) const = default;
  };

  void InitializeConditions(
      absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>& conditions,
      const common::SegmentSet& changed_segments, bool include_init_font) const;

  static absl::StatusOr<std::optional<ConditionAndSegments>>
  EdgeConditionsToActivationCondition(
      const dep_graph::EdgeConditionsCnf& edge_conditions,
      const absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>&
          node_conditions);

  static absl::StatusOr<bool> PropagateNodeCondition(
      dep_graph::Node n,
      const absl::flat_hash_map<dep_graph::Node,
                                std::vector<dep_graph::EdgeConditionsCnf>>&
          incoming_edges,
      const absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>&
          input_conditions,
      absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>&
          output_conditions,
      absl::flat_hash_set<dep_graph::Node>& modified);

  absl::Status PropagateConditions(
      const absl::flat_hash_map<dep_graph::Node,
                                std::vector<dep_graph::EdgeConditionsCnf>>&
          incoming_edges,
      const std::vector<std::vector<dep_graph::Node>>& sccs,
      absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>& conditions,
      absl::flat_hash_set<dep_graph::Node>& modified) const;

  absl::Status PropagateConditionsSinglePass(
      const absl::flat_hash_map<dep_graph::Node,
                                std::vector<dep_graph::EdgeConditionsCnf>>&
          incoming_edges,
      const absl::flat_hash_set<dep_graph::Node>& nodes_to_update,
      const absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>&
          input_conditions,
      absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>&
          output_conditions,
      absl::flat_hash_set<dep_graph::Node>& modified) const;

  static absl::StatusOr<std::unique_ptr<DependencyClosure>> CreateInternal(
      const RequestedSegmentationInformation* segmentation_info,
      hb_face_t* face, const ift::common::DataFileResolver& resolver,
      bool is_immutable) {
    dep_graph::DependencyGraph graph = TRY(
        dep_graph::DependencyGraph::Create(segmentation_info, face, resolver));
    auto result = std::unique_ptr<DependencyClosure>(new DependencyClosure(
        std::move(graph), segmentation_info, face, is_immutable));

    result->init_font_nodes_ = TRY(result->ComputeInitFontNodes());
    TRYV(result->InitNodeConditionsCache(ift::common::SegmentSet::all(),
                                         /*include_init_font=*/true));
    return result;
  }

  DependencyClosure(dep_graph::DependencyGraph&& graph,
                    const RequestedSegmentationInformation* segmentation_info,
                    hb_face_t* face, bool is_immutable = false)
      : segmentation_info_(segmentation_info),
        original_face_(ift::common::make_hb_face(hb_face_reference(face))),
        graph_(std::move(graph)),
        is_immutable_(is_immutable) {}

  absl::Status InitNodeConditionsCache(
      const common::SegmentSet& changed_segments, bool include_init_font);
  void UpdateNodeConditionsCache(segment_index_t base_segment,
                                 const common::SegmentSet& segments);
  void UpdateNodeConditionInCache(dep_graph::Node node,
                                  ConditionAndSegments& entry,
                                  ActivationCondition new_condition,
                                  common::SegmentSet new_interacting_segments);

  const RequestedSegmentationInformation* segmentation_info_;
  ift::common::hb_face_unique_ptr original_face_;
  dep_graph::DependencyGraph graph_;

  // Inert segments are segments that:
  // - Appear only in a single unitary condition, that is
  //   they do not interact with any other segments.
  ift::common::SegmentSet inert_segments_;

  absl::flat_hash_map<glyph_id_t, ActivationCondition> glyph_condition_cache_;
  ift::common::GlyphSet always_true_glyphs_;
  absl::flat_hash_map<glyph_id_t, common::SegmentSet> glyph_interacting_segment_cache_;
  absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>
      node_condition_cache_;

  absl::flat_hash_map<segment_index_t, absl::flat_hash_set<dep_graph::Node>>
      node_conditions_with_segment_;
  absl::flat_hash_map<segment_index_t, absl::flat_hash_set<dep_graph::Node>>
      node_interacting_segments_with_segment_;

  absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>
      phase_node_condition_cache_
          [dep_graph::DependencyGraph::kNumberOfClosurePhases];

  // Cache for CollectIncomingEdges results for non-Init phases.
  absl::flat_hash_map<
      uint32_t,
      std::optional<absl::flat_hash_map<
          dep_graph::Node, std::vector<dep_graph::EdgeConditionsCnf>>>>
      incoming_edges_cache_;

  // Nodes belonging to the unsegmented initial font.
  absl::flat_hash_set<dep_graph::Node> init_font_nodes_;

  bool is_immutable_ = false;
  bool init_font_caches_released_ = false;
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_DEPENDENCY_CLOSURE_H_