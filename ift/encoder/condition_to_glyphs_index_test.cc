#include "ift/encoder/condition_to_glyphs_index.h"

#include <optional>
#include <utility>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_map.h"
#include "gtest/gtest.h"
#include "ift/common/int_set.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/types.h"

namespace ift::encoder {

using ift::common::GlyphSet;

TEST(ConditionToGlyphsIndexTest, InternsPointersAcrossSecondaryIndices) {
  ConditionToGlyphsIndex<true> index;
  ActivationCondition c_excl = ActivationCondition::exclusive_segment(0, 0);
  ActivationCondition c_or = ActivationCondition::or_segments({1, 2}, 0);

  ASSERT_TRUE(index.Add(c_excl, {10, 11}).ok());
  ASSERT_TRUE(index.Union(c_or, {20}).ok());
  ASSERT_TRUE(index.Union(c_or, {21}).ok());

  ASSERT_EQ(index.ConditionsAndGlyphs().size(), 2u);
  const ActivationCondition* canon_excl =
      &index.ConditionsAndGlyphs().find(c_excl)->first;
  const ActivationCondition* canon_or =
      &index.ConditionsAndGlyphs().find(c_or)->first;

  EXPECT_EQ(index.GlyphToCondition().at(10), canon_excl);
  EXPECT_EQ(index.GlyphToCondition().at(11), canon_excl);
  EXPECT_EQ(index.GlyphToCondition().at(20), canon_or);
  EXPECT_EQ(index.GlyphToCondition().at(21), canon_or);

  EXPECT_EQ(index.TriggeringSegmentToConditions().at(0),
            (absl::flat_hash_set<const ActivationCondition*>{canon_excl}));
  EXPECT_EQ(index.TriggeringSegmentToConditions().at(1),
            (absl::flat_hash_set<const ActivationCondition*>{canon_or}));
  EXPECT_EQ(index.TriggeringSegmentToConditions().at(2),
            (absl::flat_hash_set<const ActivationCondition*>{canon_or}));

  ASSERT_EQ(index.OrderedConditions().size(), 2u);
  EXPECT_TRUE(index.OrderedConditions().contains(canon_excl));
  EXPECT_TRUE(index.OrderedConditions().contains(canon_or));

  // Transparent lower_bound using ActivationCondition values.
  auto lb_excl = index.OrderedConditions().lower_bound(
      ActivationCondition::exclusive_segment(0, 0));
  ASSERT_NE(lb_excl, index.OrderedConditions().end());
  EXPECT_EQ(*lb_excl, canon_excl);

  // exclusive_segment(5, 0) orders after exclusive_segment(0, 0) and before
  // or_segments({1, 2}, 0) since size-1 sets sort before size-2 sets.
  auto lb_or = index.OrderedConditions().lower_bound(
      ActivationCondition::exclusive_segment(5, 0));
  ASSERT_NE(lb_or, index.OrderedConditions().end());
  EXPECT_EQ(*lb_or, canon_or);

  EXPECT_EQ(index.OrderedConditions().lower_bound(
                ActivationCondition::and_segments({1, 2}, 0)),
            index.OrderedConditions().end());
}

TEST(ConditionToGlyphsIndexTest, InvalidateAndRemoveMaintainPointerHygiene) {
  ConditionToGlyphsIndex<true> index;
  ActivationCondition c1 = ActivationCondition::or_segments({0, 1}, 0);
  ActivationCondition c2 = ActivationCondition::or_segments({1, 2}, 0);

  ASSERT_TRUE(index.Add(c1, {10, 11}).ok());
  ASSERT_TRUE(index.Add(c2, {20}).ok());

  const ActivationCondition* canon_c1 =
      &index.ConditionsAndGlyphs().find(c1)->first;

  // Partial invalidation keeps the condition node and its pointer alive.
  std::optional<ActivationCondition> removed = index.Invalidate(10);
  ASSERT_TRUE(removed.has_value());
  EXPECT_EQ(*removed, c1);
  EXPECT_EQ(index.GlyphToCondition().find(10), index.GlyphToCondition().end());
  EXPECT_EQ(index.GlyphToCondition().at(11), canon_c1);
  EXPECT_EQ(index.ConditionsAndGlyphs().at(c1), (GlyphSet{11}));
  EXPECT_TRUE(index.OrderedConditions().contains(canon_c1));

  // Invalidating the last glyph extracts and cleans up all secondary indices.
  removed = index.Invalidate(11);
  ASSERT_TRUE(removed.has_value());
  EXPECT_EQ(*removed, c1);
  EXPECT_FALSE(index.ConditionsAndGlyphs().contains(c1));
  EXPECT_EQ(index.OrderedConditions().size(), 1u);
  EXPECT_EQ(index.TriggeringSegmentToConditions().find(0),
            index.TriggeringSegmentToConditions().end());

  const ActivationCondition* canon_c2 =
      &index.ConditionsAndGlyphs().find(c2)->first;
  EXPECT_EQ(index.TriggeringSegmentToConditions().at(1),
            (absl::flat_hash_set<const ActivationCondition*>{canon_c2}));

  // Remove using a reference into the index's own node key must remain safe.
  index.Remove(*canon_c2);
  EXPECT_TRUE(index.ConditionsAndGlyphs().empty());
  EXPECT_TRUE(index.OrderedConditions().empty());
  EXPECT_TRUE(index.GlyphToCondition().empty());
  EXPECT_TRUE(index.TriggeringSegmentToConditions().empty());
}

TEST(ConditionToGlyphsIndexTest, ValueBasedEqualityAcrossIndependentIndices) {
  ConditionToGlyphsIndex<true> a;
  ConditionToGlyphsIndex<true> b;

  ActivationCondition c1 = ActivationCondition::exclusive_segment(0, 0);
  ActivationCondition c2 = ActivationCondition::and_segments({1, 2}, 0);

  ASSERT_TRUE(a.Add(c1, {1, 2}).ok());
  ASSERT_TRUE(a.Add(c2, {3}).ok());

  ASSERT_TRUE(b.Add(c2, {3}).ok());
  ASSERT_TRUE(b.Add(c1, {1, 2}).ok());

  // Different canonical node addresses, identical logical mappings.
  EXPECT_NE(&a.ConditionsAndGlyphs().find(c1)->first,
            &b.ConditionsAndGlyphs().find(c1)->first);
  EXPECT_EQ(a, b);

  // Different glyphs break equality.
  ASSERT_TRUE(b.Union(c2, {4}).ok());
  EXPECT_NE(a, b);
  ASSERT_TRUE(a.Union(c2, {4}).ok());
  EXPECT_EQ(a, b);

  // Also test unordered variant.
  ConditionToGlyphsIndex<false> u1;
  ConditionToGlyphsIndex<false> u2;
  ASSERT_TRUE(u1.Add(c1, {1}).ok());
  ASSERT_TRUE(u2.Add(c1, {1}).ok());
  EXPECT_EQ(u1, u2);
  ASSERT_TRUE(u2.Add(c2, {2}).ok());
  EXPECT_NE(u1, u2);
}

TEST(ConditionToGlyphsIndexTest, MovePreservesSecondaryIndexPointers) {
  ConditionToGlyphsIndex<true> src;
  ActivationCondition c1 = ActivationCondition::exclusive_segment(0, 0);
  ActivationCondition c2 = ActivationCondition::or_segments({1, 2}, 0);
  ASSERT_TRUE(src.Add(c1, {10, 11}).ok());
  ASSERT_TRUE(src.Add(c2, {20}).ok());
  const ActivationCondition* orig_c1 =
      &src.ConditionsAndGlyphs().find(c1)->first;

  ConditionToGlyphsIndex<true> moved(std::move(src));
  EXPECT_EQ(&moved.ConditionsAndGlyphs().find(c1)->first, orig_c1);
  EXPECT_EQ(moved.GlyphToCondition().at(10), orig_c1);
  EXPECT_TRUE(moved.OrderedConditions().contains(orig_c1));

  ConditionToGlyphsIndex<true> dst;
  ASSERT_TRUE(dst.Add(ActivationCondition::exclusive_segment(9, 0), {99}).ok());
  dst = std::move(moved);
  EXPECT_EQ(dst.GlyphToCondition().at(10), orig_c1);
  EXPECT_EQ(dst.GlyphToCondition().find(99), dst.GlyphToCondition().end());

  // Mutate after move to ensure internal invariants remain intact.
  std::optional<ActivationCondition> inv = dst.Invalidate(20);
  ASSERT_TRUE(inv.has_value());
  EXPECT_EQ(*inv, c2);
  EXPECT_EQ(dst.ConditionsAndGlyphs().size(), 1u);
  EXPECT_EQ(dst.OrderedConditions().size(), 1u);
}

}  // namespace ift::encoder
