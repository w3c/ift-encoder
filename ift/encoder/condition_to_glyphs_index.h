#ifndef IFT_ENCODER_CONDITION_TO_GLYPHS_INDEX_H_
#define IFT_ENCODER_CONDITION_TO_GLYPHS_INDEX_H_

#include <optional>
#include <utility>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_map.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "ift/common/int_set.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/types.h"

namespace ift::encoder {

struct ConditionPtrLess {
  using is_transparent = void;

  bool operator()(const ActivationCondition* a,
                  const ActivationCondition* b) const {
    return *a < *b;
  }
  bool operator()(const ActivationCondition* a,
                  const ActivationCondition& b) const {
    return *a < b;
  }
  bool operator()(const ActivationCondition& a,
                  const ActivationCondition* b) const {
    return a < *b;
  }
};

// Stores a mapping from ActivationCondition to a set of glyphs.
//
// Also maintains the reverse mapping indices using pointers to the canonical
// conditions owned by `conditions_and_glyphs_`.
template <bool keep_ordered>
class ConditionToGlyphsIndex {
 public:
  ConditionToGlyphsIndex() = default;
  // Secondary indices store raw pointers into `conditions_and_glyphs_`, so
  // copying is disabled while moves remain valid due to node pointer stability.
  ConditionToGlyphsIndex(const ConditionToGlyphsIndex&) = delete;
  ConditionToGlyphsIndex& operator=(const ConditionToGlyphsIndex&) = delete;
  ConditionToGlyphsIndex(ConditionToGlyphsIndex&&) = default;
  ConditionToGlyphsIndex& operator=(ConditionToGlyphsIndex&&) = default;

  std::optional<ActivationCondition> Invalidate(glyph_id_t gid) {
    auto it = glyph_to_condition_.find(gid);
    if (it == glyph_to_condition_.end()) {
      return std::nullopt;
    }

    const ActivationCondition* condition_ptr = it->second;
    auto glyphs_it = conditions_and_glyphs_.find(*condition_ptr);

    glyphs_it->second.erase(gid);
    glyph_to_condition_.erase(it);

    if (glyphs_it->second.empty()) {
      RemoveFromSecondaryIndices(condition_ptr);
      auto node = conditions_and_glyphs_.extract(glyphs_it);
      return std::move(node.key());
    }
    return *condition_ptr;
  }

  void Remove(const ActivationCondition& condition) {
    auto it = conditions_and_glyphs_.find(condition);
    if (it == conditions_and_glyphs_.end()) {
      return;
    }

    for (glyph_id_t gid : it->second) {
      glyph_to_condition_.erase(gid);
    }

    RemoveFromSecondaryIndices(&it->first);
    conditions_and_glyphs_.erase(it);
  }

  absl::Status Union(ActivationCondition condition, common::GlyphSet glyphs) {
    auto [it, did_insert] =
        conditions_and_glyphs_.try_emplace(std::move(condition));
    const ActivationCondition* condition_ptr = &it->first;
    it->second.union_set(glyphs);
    if (did_insert) {
      if constexpr (keep_ordered) {
        ordered_conditions_.insert(condition_ptr);
      }
      for (segment_index_t s : condition_ptr->TriggeringSegments()) {
        triggering_segment_to_conditions_[s].insert(condition_ptr);
      }
    }

    for (glyph_id_t gid : glyphs) {
      auto [glyph_it, glyph_inserted] =
          glyph_to_condition_.try_emplace(gid, condition_ptr);
      if (!glyph_inserted && glyph_it->second != condition_ptr) {
        return absl::InternalError(absl::StrCat(
            "glyph_to_condition mapping for g", gid,
            " does not match existing one. New condition = ",
            condition_ptr->ToString(),
            ", existing condition = ", glyph_it->second->ToString()));
      }
    }

    return absl::OkStatus();
  }

  absl::Status Add(ActivationCondition condition, common::GlyphSet glyphs) {
    auto [new_value_it, did_insert] =
        conditions_and_glyphs_.try_emplace(std::move(condition));
    const ActivationCondition* condition_ptr = &new_value_it->first;
    const common::GlyphSet* added_glyphs = &glyphs;

    if (!did_insert) {
      // If there's an existing value it must match what we're trying to add
      if (!new_value_it->second.is_subset_of(glyphs)) {
        return absl::InternalError(absl::StrCat(
            "Trying to add a condition and glyph mapping (",
            condition_ptr->ToString(), " => ", glyphs.ToString(),
            ") which "
            "would override an existing mapping (",
            new_value_it->first.ToString(), " => ",
            new_value_it->second.ToString(), ") to a different value."));
      }

      // We allow overrides that only increase the glyph set.
      glyphs.subtract(new_value_it->second);
      new_value_it->second.union_set(glyphs);
    } else {
      new_value_it->second = std::move(glyphs);
      added_glyphs = &new_value_it->second;
      if constexpr (keep_ordered) {
        ordered_conditions_.insert(condition_ptr);
      }
      for (segment_index_t s : condition_ptr->TriggeringSegments()) {
        triggering_segment_to_conditions_[s].insert(condition_ptr);
      }
    }

    for (glyph_id_t gid : *added_glyphs) {
      bool glyph_inserted =
          glyph_to_condition_.try_emplace(gid, condition_ptr).second;
      if (!glyph_inserted) {
        return absl::InternalError(
            "Unexpected existing glyph to condition mapping.");
      }
    }

    return absl::OkStatus();
  }

  const absl::node_hash_map<ActivationCondition, common::GlyphSet>&
  ConditionsAndGlyphs() const {
    return conditions_and_glyphs_;
  }

  const absl::btree_set<const ActivationCondition*, ConditionPtrLess>&
  OrderedConditions() const {
    return ordered_conditions_;
  }

  const absl::flat_hash_map<glyph_id_t, const ActivationCondition*>&
  GlyphToCondition() const {
    return glyph_to_condition_;
  }

  const absl::flat_hash_map<segment_index_t,
                            absl::flat_hash_set<const ActivationCondition*>>&
  TriggeringSegmentToConditions() const {
    return triggering_segment_to_conditions_;
  }

  bool operator==(const ConditionToGlyphsIndex& other) const {
    if (conditions_and_glyphs_ != other.conditions_and_glyphs_) {
      return false;
    }
    if constexpr (keep_ordered) {
      if (ordered_conditions_.size() != other.ordered_conditions_.size()) {
        return false;
      }
    }
    if (glyph_to_condition_.size() != other.glyph_to_condition_.size()) {
      return false;
    }
    for (const auto& [gid, cond_ptr] : glyph_to_condition_) {
      auto other_it = other.glyph_to_condition_.find(gid);
      if (other_it == other.glyph_to_condition_.end() ||
          *cond_ptr != *other_it->second) {
        return false;
      }
    }
    if (triggering_segment_to_conditions_.size() !=
        other.triggering_segment_to_conditions_.size()) {
      return false;
    }
    for (const auto& [seg, cond_ptrs] : triggering_segment_to_conditions_) {
      auto other_seg_it = other.triggering_segment_to_conditions_.find(seg);
      if (other_seg_it == other.triggering_segment_to_conditions_.end() ||
          cond_ptrs.size() != other_seg_it->second.size()) {
        return false;
      }
      for (const ActivationCondition* cond_ptr : cond_ptrs) {
        auto other_cond_it = other.conditions_and_glyphs_.find(*cond_ptr);
        if (other_cond_it == other.conditions_and_glyphs_.end() ||
            !other_seg_it->second.contains(&other_cond_it->first)) {
          return false;
        }
      }
    }
    return true;
  }

 private:
  // Must be invoked before erasing or extracting `condition_ptr`'s node from
  // `conditions_and_glyphs_` since erasing from `ordered_conditions_` and
  // reading `TriggeringSegments()` dereferences `condition_ptr`.
  void RemoveFromSecondaryIndices(const ActivationCondition* condition_ptr) {
    if constexpr (keep_ordered) {
      ordered_conditions_.erase(condition_ptr);
    }

    for (segment_index_t s : condition_ptr->TriggeringSegments()) {
      auto it = triggering_segment_to_conditions_.find(s);
      if (it != triggering_segment_to_conditions_.end()) {
        it->second.erase(condition_ptr);
        if (it->second.empty()) {
          triggering_segment_to_conditions_.erase(it);
        }
      }
    }
  }

  // Canonical owner of all ActivationCondition keys; declared first so it
  // outlives the pointer-based secondary indices below on destruction.
  absl::node_hash_map<ActivationCondition, common::GlyphSet>
      conditions_and_glyphs_;
  absl::btree_set<const ActivationCondition*, ConditionPtrLess>
      ordered_conditions_;

  absl::flat_hash_map<glyph_id_t, const ActivationCondition*>
      glyph_to_condition_;
  absl::flat_hash_map<segment_index_t,
                      absl::flat_hash_set<const ActivationCondition*>>
      triggering_segment_to_conditions_;
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_CONDITION_TO_GLYPHS_INDEX_H_
