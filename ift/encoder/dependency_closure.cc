#include "ift/encoder/dependency_closure.h"

#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "ift/common/font_helper.h"
#include "ift/common/hb_set_unique_ptr.h"
#include "ift/common/int_set.h"
#include "ift/dep_graph/dependency_graph.h"
#include "ift/dep_graph/node.h"
#include "ift/dep_graph/pending_edge.h"
#include "ift/dep_graph/traversal.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/requested_segmentation_information.h"
#include "ift/encoder/types.h"

using ift::config::Features;

using absl::btree_set;
using absl::flat_hash_map;
using absl::flat_hash_set;
using absl::Status;
using absl::StatusOr;
using ift::common::CodepointSet;
using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_set_unique_ptr;
using ift::common::IntSet;
using ift::common::SegmentSet;
using ift::dep_graph::DependencyGraph;
using ift::dep_graph::EdgeConditionsCnf;
using ift::dep_graph::Node;
using ift::dep_graph::PendingEdge;
using ift::dep_graph::Traversal;
using ift::dep_graph::TraversalContext;

namespace ift::encoder {

Status DependencyClosure::SegmentsMerged(segment_index_t base_segment,
                                         const SegmentSet& segments) {
  if (is_immutable_) {
    return absl::FailedPreconditionError(
        "Cannot merge segments on an immutable DependencyClosure.");
  }
  if (!segmentation_info_->SegmentsAreDisjoint()) {
    VLOG(1) << "DependencyClosure::SegmentsMerged() (non-disjoint)";
    // Non-disjoint segments cannot use in-place segment-id replacement and
    // require recomputing conditions for the affected segments.
    return InitNodeConditionsCache(segments, /*include_init_font=*/false);
  }

  VLOG(1) << "DependencyClosure::SegmentsMerged()";

  // Manually update the glyph condition cache.
  UpdateNodeConditionsCache(base_segment, segments);
  return absl::OkStatus();
}

Status DependencyClosure::SegmentsReset() {
  VLOG(1) << "DependencyClosure::SegmentsReset()";
  if (is_immutable_) {
    return absl::FailedPreconditionError(
        "Cannot reset segments on an immutable DependencyClosure.");
  }
  if (init_font_caches_released_) {
    return absl::FailedPreconditionError(
        "Cannot reset segments after init caches have been released.");
  }
  incoming_edges_cache_[0].reset();
  node_condition_cache_.clear();
  for (auto& cache : phase_node_condition_cache_) {
    cache.clear();
  }
  return InitNodeConditionsCache(SegmentSet::all(), /*include_init_font=*/true);
}

Status DependencyClosure::SegmentsClearedToInitFont(
    const SegmentSet& cleared_segments) {
  if (is_immutable_) {
    return absl::FailedPreconditionError(
        "Cannot clear segments on an immutable DependencyClosure.");
  }
  if (init_font_caches_released_) {
    return absl::FailedPreconditionError(
        "Cannot clear segments after init caches have been released.");
  }
  if (cleared_segments.empty()) {
    return absl::OkStatus();
  }
  init_font_nodes_ = TRY(ComputeInitFontNodes());
  if (!segmentation_info_->SegmentsAreDisjoint()) {
    return SegmentsReset();
  }

  auto affected_nodes = SegmentsToInteractingNode(cleared_segments);
  for (Node node : affected_nodes) {
    auto it = node_condition_cache_.find(node);
    if (it == node_condition_cache_.end()) {
      continue;
    }

    ActivationCondition new_condition =
        it->second.condition.RemoveIntersectingSubgroups(cleared_segments);
    SegmentSet new_interacting_segments = it->second.interacting_segments;
    new_interacting_segments.subtract(cleared_segments);
    UpdateNodeConditionInCache(node, it->second, std::move(new_condition),
                               std::move(new_interacting_segments));
  }

  inert_segments_ = ComputeInertSegments(glyph_condition_cache_);
  return absl::OkStatus();
}

void DependencyClosure::ReleaseInitFontCaches() {
  // Assigning empty containers guarantees backing arrays are freed.
  for (auto& cache : phase_node_condition_cache_) {
    cache = {};
  }
  incoming_edges_cache_ = {};
  init_font_nodes_ = {};
  init_font_caches_released_ = true;
}

Status DependencyClosure::InitNodeConditionsCache(
    const common::SegmentSet& changed_segments, bool include_init_font) {
  TRYV(UpdateAllNodeConditions(changed_segments, include_init_font));

  node_conditions_with_segment_.clear();
  node_interacting_segments_with_segment_.clear();
  glyph_condition_cache_.clear();
  always_true_glyphs_.clear();
  glyph_interacting_segment_cache_.clear();
  for (const auto& [n, v] : node_condition_cache_) {
    for (segment_index_t s : v.condition.TriggeringSegments()) {
      node_conditions_with_segment_[s].insert(n);
    }
    for (segment_index_t s : v.interacting_segments) {
      node_interacting_segments_with_segment_[s].insert(n);
    }
    if (n.IsGlyph() &&
        segmentation_info_->NonClosedInputGlyphs().contains(n.Id())) {
      glyph_condition_cache_.insert({n.Id(), v.condition});
      glyph_interacting_segment_cache_.insert({n.Id(), v.interacting_segments});
      if (v.condition.IsAlwaysTrue()) {
        always_true_glyphs_.insert(n.Id());
      }
    }
  }

  inert_segments_ = ComputeInertSegments(glyph_condition_cache_);

  return absl::OkStatus();
}

void DependencyClosure::UpdateNodeConditionInCache(
    Node node, ConditionAndSegments& entry, ActivationCondition new_condition,
    SegmentSet new_interacting_segments) {
  for (segment_index_t s : entry.condition.TriggeringSegments()) {
    if (auto map_it = node_conditions_with_segment_.find(s);
        map_it != node_conditions_with_segment_.end()) {
      map_it->second.erase(node);
    }
  }
  for (segment_index_t s : entry.interacting_segments) {
    if (auto map_it = node_interacting_segments_with_segment_.find(s);
        map_it != node_interacting_segments_with_segment_.end()) {
      map_it->second.erase(node);
    }
  }

  entry.condition = std::move(new_condition);
  entry.interacting_segments = std::move(new_interacting_segments);

  if (node.IsGlyph() &&
      segmentation_info_->NonClosedInputGlyphs().contains(node.Id())) {
    glyph_condition_cache_.insert_or_assign(node.Id(), entry.condition);
    glyph_interacting_segment_cache_.insert_or_assign(
        node.Id(), entry.interacting_segments);
    if (entry.condition.IsAlwaysTrue()) {
      always_true_glyphs_.insert(node.Id());
    }
  }

  for (segment_index_t s : entry.condition.TriggeringSegments()) {
    node_conditions_with_segment_[s].insert(node);
  }
  for (segment_index_t s : entry.interacting_segments) {
    node_interacting_segments_with_segment_[s].insert(node);
  }
}

void DependencyClosure::UpdateNodeConditionsCache(
    segment_index_t base_segment, const common::SegmentSet& segments) {
  auto affected_nodes = SegmentsToInteractingNode(segments);

  bool base_is_inert = true;

  for (Node node : affected_nodes) {
    auto it = node_condition_cache_.find(node);
    if (it == node_condition_cache_.end()) {
      continue;
    }

    ActivationCondition new_condition =
        it->second.condition.ReplaceSegments(base_segment, segments);
    SegmentSet new_segments = it->second.interacting_segments;
    if (new_segments.intersects(segments)) {
      new_segments.subtract(segments);
      new_segments.insert(base_segment);
    }

    if (!new_condition.IsUnitary()) {
      base_is_inert = false;
    }

    UpdateNodeConditionInCache(node, it->second, std::move(new_condition),
                               std::move(new_segments));
  }

  inert_segments_.subtract(segments);
  if (base_is_inert) {
    inert_segments_.insert(base_segment);
  } else {
    inert_segments_.erase(base_segment);
  }
}

GlyphSet DependencyClosure::SegmentsToAffectedGlyphs(
    const SegmentSet& segments) const {
  auto nodes = SegmentsToAffectedNodeConditions(segments);
  GlyphSet out;
  for (auto node : nodes) {
    if (node.IsGlyph()) {
      out.insert(node.Id());
    }
  }
  return out;
}

flat_hash_set<Node> DependencyClosure::SegmentsToAffectedNodeConditions(
    const SegmentSet& segments) const {
  flat_hash_set<Node> nodes;
  for (segment_index_t s : segments) {
    auto it = node_conditions_with_segment_.find(s);
    if (it != node_conditions_with_segment_.end()) {
      nodes.insert(it->second.begin(), it->second.end());
    }
  }
  return nodes;
}

flat_hash_set<Node> DependencyClosure::SegmentsToInteractingNode(
    const SegmentSet& segments) const {
  flat_hash_set<Node> nodes;
  for (segment_index_t s : segments) {
    auto it = node_interacting_segments_with_segment_.find(s);
    if (it != node_interacting_segments_with_segment_.end()) {
      nodes.insert(it->second.begin(), it->second.end());
    }
  }
  return nodes;
}

StatusOr<SegmentSet> DependencyClosure::SegmentsThatInteractWith(
    const SubsetDefinition& def) const {
  flat_hash_set<Node> nodes;
  for (hb_codepoint_t u : def.codepoints) {
    nodes.insert(Node::Unicode(u));
  }
  for (glyph_id_t g : def.gids) {
    nodes.insert(Node::Glyph(g));
  }
  for (hb_tag_t f : def.feature_tags) {
    nodes.insert(Node::Feature(f));
  }
  return SegmentsThatInteractWith(nodes);
}

StatusOr<SegmentSet> DependencyClosure::SegmentsThatInteractWith(
    const GlyphSet& glyphs) const {
  flat_hash_set<Node> nodes;
  for (glyph_id_t gid : glyphs) {
    nodes.insert(Node::Glyph(gid));
  }
  return SegmentsThatInteractWith(nodes);
}

StatusOr<SegmentSet> DependencyClosure::SegmentsThatInteractWith(
    const absl::flat_hash_set<dep_graph::Node> nodes) const {
  btree_set<Node> to_check;
  to_check.insert(nodes.begin(), nodes.end());

  // Expand to_check to include anything down stream of the input
  // node set.
  auto traversal =
      TRY(graph_.ClosureTraversal(to_check, nullptr, nullptr, DependencyGraph::NO_CONTEXT));
  for (glyph_id_t g : traversal.ReachedGlyphs()) {
    to_check.insert(Node::Glyph(g));
  }
  for (hb_codepoint_t u : traversal.ReachedCodepoints()) {
    to_check.insert(Node::Unicode(u));
  }
  for (hb_tag_t f : traversal.ReachedLayoutFeatures()) {
    to_check.insert(Node::Feature(f));
  }

  SegmentSet out;
  for (Node node : to_check) {
    auto it = node_condition_cache_.find(node);
    if (it == node_condition_cache_.end()) {
      continue;
    }
    out.union_set(it->second.condition.TriggeringSegments());
  }
  return out;
}

void DependencyClosure::InitializeConditions(
    flat_hash_map<dep_graph::Node, ConditionAndSegments>& conditions,
    const SegmentSet& changed_segments, bool include_init_font) const {
  if (include_init_font) {
    for (const auto& n : init_font_nodes_) {
      conditions.insert_or_assign(n, {ActivationCondition::True(0), {}});
    }
  }

  for (segment_index_t s : changed_segments) {
    if (s >= segmentation_info_->Segments().size()) {
      break;
    }

    Node n = Node::Segment(s);
    if (!segmentation_info_->Segments().at(s).Definition().Empty()) {
      conditions.insert_or_assign(
          n, {ActivationCondition::exclusive_segment(s, 0), {s}});
    } else {
      conditions.erase(n);
    }
  }
}

StatusOr<std::optional<DependencyClosure::ConditionAndSegments>>
DependencyClosure::EdgeConditionsToActivationCondition(
    const dep_graph::EdgeConditionsCnf& edge_conditions,
    const absl::flat_hash_map<dep_graph::Node, ConditionAndSegments>&
        node_conditions) {
  if (edge_conditions.empty()) {
    return absl::InternalError("edge_conditions cannot be empty.");
  }

  std::optional<ConditionAndSegments> out;

  for (const std::vector<Node>& node_group : edge_conditions) {
    if (node_group.empty()) {
      return absl::InternalError("Unexpected empty node condition group.");
    }

    std::vector<const ActivationCondition*> group_conditions;
    group_conditions.reserve(node_group.size());
    SegmentSet group_interacting_segments;

    for (Node node : node_group) {
      auto it = node_conditions.find(node);
      if (it == node_conditions.end()) {
        // The condition for this node is FALSE. Since it's combined
        // with OR with other nodes in the group we can just skip
        continue;
      }

      group_conditions.push_back(&it->second.condition);
      group_interacting_segments.union_set(it->second.interacting_segments);
    }

    if (group_conditions.empty()) {
      // If group_conditions is empty that means it's FALSE, and since the group
      // condition combines with AND with other sub-groups, the whole expression
      // is also false.
      return std::nullopt;
    }

    ConditionAndSegments group_condition{
        TRY(ActivationCondition::OrAll(group_conditions)),
        std::move(group_interacting_segments),
    };

    if (!out.has_value()) {
      out = std::move(group_condition);
    } else {
      out->condition =
          ActivationCondition::And(out->condition, group_condition.condition);
      out->interacting_segments.union_set(group_condition.interacting_segments);
    }
  }

  return out;
}

StatusOr<bool> DependencyClosure::PropagateNodeCondition(
    Node n,
    const flat_hash_map<Node, std::vector<EdgeConditionsCnf>>& incoming_edges,
    const flat_hash_map<Node, ConditionAndSegments>& input_conditions,
    flat_hash_map<Node, ConditionAndSegments>& output_conditions,
    flat_hash_set<Node>& modified) {
  auto it = incoming_edges.find(n);
  if (it == incoming_edges.end()) {
    // we only process nodes that have incoming edges within each phase.
    return false;
  }

  auto node_conditions_it = output_conditions.find(n);
  if (node_conditions_it != output_conditions.end() &&
      node_conditions_it->second.condition.IsAlwaysTrue()) {
    // If node is always true, it's condition cannot change further.
    return false;
  }

  std::vector<ActivationCondition> edge_conditions;
  edge_conditions.reserve(it->second.size() + 1);
  SegmentSet complete_interacting_segments;
  if (node_conditions_it != output_conditions.end()) {
    edge_conditions.push_back(node_conditions_it->second.condition);
    complete_interacting_segments =
        node_conditions_it->second.interacting_segments;
  }

  bool found_edge = false;
  for (const EdgeConditionsCnf& edge : it->second) {
    std::optional<ConditionAndSegments> condition =
        TRY(EdgeConditionsToActivationCondition(edge, input_conditions));
    if (!condition.has_value()) {
      // std::nullopt means the condition for this edge is false, since
      // it combines with OR with other edges, we can just skip it.
      continue;
    }

    found_edge = true;
    edge_conditions.push_back(std::move(condition->condition));
    complete_interacting_segments.union_set(condition->interacting_segments);
  }

  if (!found_edge) {
    // If no condition has been found, the condition for this node in this
    // phase is FALSE so don't add a entry into the output_conditions map.
    return false;
  }

  ConditionAndSegments combined{
      TRY(ActivationCondition::OrAll(edge_conditions)),
      std::move(complete_interacting_segments),
  };

  if (node_conditions_it == output_conditions.end()) {
    output_conditions.insert({n, std::move(combined)});
    modified.insert(n);
    return true;
  }

  if (combined != node_conditions_it->second) {
    node_conditions_it->second = std::move(combined);
    modified.insert(n);
    return true;
  }

  return false;
}

Status DependencyClosure::PropagateConditions(
    const flat_hash_map<Node, std::vector<EdgeConditionsCnf>>& incoming_edges,
    const std::vector<std::vector<Node>>& sccs,
    flat_hash_map<Node, ConditionAndSegments>& node_conditions,
    flat_hash_set<Node>& modified) const {
  for (const std::vector<Node>& scc : sccs) {
    // strongly connect components have cycles so we need to iteratively
    // propagate conditions through the cycle until they stop changing.
    // Since conditions can only grow this is gauranteed to stop eventually.
    bool changed = true;
    while (changed) {
      changed = false;
      for (Node n : scc) {
        changed |= TRY(PropagateNodeCondition(
            n, incoming_edges, node_conditions, node_conditions, modified));
      }

      if (scc.size() == 1) {
        // If the component has only one node we can assume the condition
        // is already stabilized and shortcut a second check.
        break;
      }
    }
  }

  return absl::OkStatus();
}

Status DependencyClosure::PropagateConditionsSinglePass(
    const flat_hash_map<Node, std::vector<EdgeConditionsCnf>>& incoming_edges,
    const flat_hash_set<Node>& nodes_to_update,
    const flat_hash_map<Node, ConditionAndSegments>& input_conditions,
    flat_hash_map<Node, ConditionAndSegments>& output_conditions,
    flat_hash_set<Node>& modified) const {
  for (Node n : nodes_to_update) {
    TRY(PropagateNodeCondition(n, incoming_edges, input_conditions,
                               output_conditions, modified));
  }
  return absl::OkStatus();
}

StatusOr<flat_hash_set<Node>> DependencyClosure::ReachableNonInitFontNodes(
    const SegmentSet& changed_segments, bool include_init_font) const {
  btree_set<Node> start_nodes;
  if (include_init_font) {
    start_nodes.insert(init_font_nodes_.begin(), init_font_nodes_.end());
  }

  for (segment_index_t s : changed_segments) {
    if (s >= segmentation_info_->Segments().size()) {
      break;
    }
    if (segmentation_info_->Segments().at(s).Definition().Empty()) {
      continue;
    }
    start_nodes.insert(Node::Segment(s));
  }

  Traversal traversal = TRY(
      graph_.ClosureTraversal(start_nodes, &segmentation_info_->FullClosure(),
                              &segmentation_info_->FullCodepointClosure(),
                              DependencyGraph::NO_CONTEXT));

  flat_hash_set<Node> reachable = traversal.ReachedNodes();
  reachable.insert(start_nodes.begin(), start_nodes.end());

  // While we want to traverse through init font nodes for reachability, we
  // don't actually want init font nodes in the final output, so remove them
  // before returning.
  for (const Node& n : init_font_nodes_) {
    reachable.erase(n);
  }

  return reachable;
}

StatusOr<flat_hash_set<Node>> DependencyClosure::ComputeInitFontNodes() const {
  flat_hash_set<Node> init_font_nodes;
  const auto& init_font = segmentation_info_->InitFont();

  init_font_nodes.insert(Node::InitFont());
  for (glyph_id_t g : init_font.ClosedInputGlyphs()) {
    init_font_nodes.insert(Node::Glyph(g));
  }
  for (hb_codepoint_t c : init_font.UnsegmentedDefinition().codepoints) {
    init_font_nodes.insert(Node::Unicode(c));
  }
  auto init_features = TRY(graph_.InitFontFeatureSet());
  for (hb_tag_t f : init_features) {
    init_font_nodes.insert(Node::Feature(f));
  }

  return init_font_nodes;
}

StatusOr<const flat_hash_map<Node, std::vector<EdgeConditionsCnf>>&>
DependencyClosure::IncomingEdgesForClosurePhase(
    uint32_t phase, const flat_hash_set<Node>* node_filter) {
  if (init_font_caches_released_) {
    return absl::FailedPreconditionError(
        "Cannot IncomingEdgesForClosurePhase after init caches have been "
        "released.");
  }
  enum UpdateType { None, Partial, Full };

  hb_tag_t table = DependencyGraph::kClosurePhaseTable[phase];
  uint32_t source_type_filter = DependencyGraph::kClosurePhaseNodeFilter[phase];
  uint32_t dest_type_filter = DependencyGraph::kClosurePhaseNodeFilter[phase];
  auto& prev_incoming_edges = incoming_edges_cache_[phase];

  UpdateType update_type = None;
  if (!prev_incoming_edges.has_value()) {
    update_type = Full;
    node_filter = nullptr;
  } else if (source_type_filter & Node::SEGMENT) {
    // Segment changes change the outgoing links on SEGMENT nodes, so if a
    // phase includes these then a partial update is needed. Only needs to
    // consider link types in the Init phase (segment/init font ->
    // unicode/feature, and bidi unicode -> unicode).
    update_type = Partial;
    source_type_filter =
        (Node::SEGMENT | Node::UNICODE | Node::INIT_FONT) & source_type_filter;
    dest_type_filter = (Node::UNICODE | Node::FEATURE) & dest_type_filter;
  }

  if (update_type == None) {
    return *prev_incoming_edges;
  }

  auto new_incoming_edges = TRY(graph_.CollectIncomingEdges(
      {table}, source_type_filter, dest_type_filter, node_filter));

  if (update_type == Full) {
    prev_incoming_edges = std::move(new_incoming_edges);
  } else {
    if (node_filter != nullptr) {
      for (const auto& n : *node_filter) {
        prev_incoming_edges->erase(n);
      }
    }
    for (const auto& [n, edges] : new_incoming_edges) {
      prev_incoming_edges->insert_or_assign(n, std::move(edges));
    }
  }

  return *prev_incoming_edges;
}

Status DependencyClosure::UpdateAllNodeConditions(
    const SegmentSet& changed_segments, bool include_init_font) {
  if (init_font_caches_released_) {
    return absl::FailedPreconditionError(
        "Cannot UpdateAllNodeConditions after init caches have been released.");
  }
  IntSet phases = graph_.ActiveClosurePhases();

  // Find all possibly affected nodes, reset their conditions.
  flat_hash_set<Node> reachable =
      TRY(ReachableNonInitFontNodes(changed_segments, include_init_font));
  for (const auto& n : reachable) {
    node_condition_cache_.erase(n);
    for (uint32_t phase : phases) {
      phase_node_condition_cache_[phase].erase(n);
    }
  }

  // This sets up the conditions for all init font and segment nodes, works with
  // either existing or new condition calculations.
  InitializeConditions(node_condition_cache_, changed_segments,
                       include_init_font);
  if (!is_immutable_) {
    for (uint32_t phase : phases) {
      InitializeConditions(phase_node_condition_cache_[phase], changed_segments,
                           include_init_font);
    }
  } else if (!phases.empty()) {
    InitializeConditions(phase_node_condition_cache_[*phases.begin()],
                         changed_segments, include_init_font);
  }

  flat_hash_set<Node> modified;
  std::optional<uint32_t> prev_phase;
  for (uint32_t phase : phases) {
    hb_tag_t table = DependencyGraph::kClosurePhaseTable[phase];
    auto next_phase = phases.lower_bound(phase);
    next_phase++;

    {
      const auto& incoming_edges =
          TRY(IncomingEdgesForClosurePhase(phase, &reachable));

      if (DependencyGraph::IsSinglePassClosurePhase(table)) {
        if (!prev_phase.has_value()) {
          return absl::InternalError(
              "Single-pass closure phase cannot be the first active phase.");
        }
        TRYV(PropagateConditionsSinglePass(
            incoming_edges, reachable, phase_node_condition_cache_[*prev_phase],
            phase_node_condition_cache_[phase], modified));
      } else {
        auto sccs = TRY(graph_.StronglyConnectedComponents(
            {table}, DependencyGraph::kClosurePhaseNodeFilter[phase],
            &reachable));

        TRYV(PropagateConditions(incoming_edges, sccs,
                                 phase_node_condition_cache_[phase], modified));
      }
    }

    if (is_immutable_) {
      incoming_edges_cache_.erase(phase);
      if (prev_phase.has_value()) {
        phase_node_condition_cache_[*prev_phase] = {};
      }
    }

    // Transfer the modified conditions forward to the next phase (or final
    // output)
    flat_hash_map<dep_graph::Node, ConditionAndSegments>*
        next_phase_conditions = &node_condition_cache_;
    if (next_phase != phases.end()) {
      next_phase_conditions = &phase_node_condition_cache_[*next_phase];
      if (is_immutable_) {
        InitializeConditions(*next_phase_conditions, changed_segments,
                             include_init_font);
      }
    }
    for (const auto& n : modified) {
      next_phase_conditions->insert_or_assign<>(
          n, phase_node_condition_cache_[phase].at(n));
    }

    prev_phase = phase;
  }

  if (is_immutable_) {
    ReleaseInitFontCaches();
  }

  return absl::OkStatus();
}

SegmentSet DependencyClosure::ComputeInertSegments(
    const absl::flat_hash_map<glyph_id_t, ActivationCondition>& conditions)
    const {
  SegmentSet candidates = segmentation_info_->NonEmptySegments();
  for (const auto& [_, condition] : conditions) {
    if (!condition.IsUnitary()) {
      candidates.subtract(condition.TriggeringSegments());
    }
  }
  return candidates;
}

}  // namespace ift::encoder