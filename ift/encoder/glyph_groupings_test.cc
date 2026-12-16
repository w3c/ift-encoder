#include "ift/encoder/glyph_groupings.h"

#include <memory>

#include "absl/container/flat_hash_map.h"
#include "absl/container/node_hash_map.h"
#include "gtest/gtest.h"
#include "ift/common/bazel_data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/dependency_closure.h"
#include "ift/encoder/glyph_closure_cache.h"
#include "ift/encoder/glyph_condition_set.h"
#include "ift/encoder/init_subset_defaults.h"
#include "ift/encoder/requested_segmentation_information.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"

namespace ift::encoder {

using absl::btree_map;
using absl::flat_hash_map;
using absl::node_hash_map;
using freq::ProbabilityBound;
using ift::common::BazelDataFileResolver;
using ift::common::CodepointSet;
using ift::common::DataFileResolver;
using ift::common::FontData;
using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_face_unique_ptr;
using ift::common::make_hb_face;
using ift::common::SegmentSet;

void PrintTo(const node_hash_map<ActivationCondition, GlyphSet>& conditions,
             std::ostream* os) {
  *os << "conditions:\n";
  for (const auto& [c, gids] : conditions) {
    *os << "  " << c.ToString() << " => " << gids.ToString();
    if (c.IsExclusive()) {
      *os << " [excl]";
    }
    *os << "\n";
  }
}

class GlyphGroupingsTest : public ::testing::Test {
 protected:
  GlyphGroupingsTest()
      : roboto_(from_file("ift/common/testdata/Roboto-Regular.ttf")),
        segments_({
            Segment({'a', 'b'}),  // s0
            Segment({'c', 'd'}),  // s1
            Segment({'e', 'f'}),  // s2
            Segment({'g'}),       // s3
            Segment({'h'}),       // s4
        }),

        glyph_groupings_(hb_face_get_glyph_count(roboto_.get())),
        glyph_groupings_simplification_(hb_face_get_glyph_count(roboto_.get()),
                                        true) {
    uint32_t num_glyphs = hb_face_get_glyph_count(roboto_.get());

    SubsetDefinition init_font_segment;
    AddInitSubsetDefaults(init_font_segment);

    resolver = *BazelDataFileResolver::CreateForTest();
    closure_cache_ =
        std::move(*GlyphClosureCache::Create(roboto_.get(), *resolver));
    requested_segmentation_info_ = *RequestedSegmentationInformation::Create(
        segments_, init_font_segment, *closure_cache_);

    glyph_conditions_ = std::make_unique<GlyphConditionSet>(num_glyphs);

    hb_font_t* font = hb_font_create(roboto_.get());
    std::vector<hb_codepoint_t> codepoints = {'a', 'b', 'c', 'd', 'e',
                                              'f', 'g', 'h', 'j', 'k'};
    for (hb_codepoint_t cp : codepoints) {
      glyph_id_t gid;
      hb_font_get_nominal_glyph(font, cp, &gid);
      cp_to_gid_[cp] = gid;
      glyphs_to_group_.insert(gid);
    }
    hb_font_destroy(font);

    // Exclusive glyphs for segment 0
    glyph_conditions_->AddAndCondition(cp_to_gid_['a'], 0);
    glyph_conditions_->AddAndCondition(cp_to_gid_['b'], 0);

    // Exclusive glyphs for segment 1
    glyph_conditions_->AddAndCondition(cp_to_gid_['c'], 1);
    glyph_conditions_->AddAndCondition(cp_to_gid_['d'], 1);

    // Exclusive glyphs for segment 3
    glyph_conditions_->AddAndCondition(cp_to_gid_['k'], 3);
    glyph_conditions_->AddAndCondition(cp_to_gid_['k'], 3);

    // Conjunctive on segments 2 and 3
    glyph_conditions_->AddAndCondition(cp_to_gid_['e'], 2);
    glyph_conditions_->AddAndCondition(cp_to_gid_['e'], 3);
    glyph_conditions_->AddAndCondition(cp_to_gid_['f'], 2);
    glyph_conditions_->AddAndCondition(cp_to_gid_['f'], 3);

    // Disjunctive on segments 3 and 4
    glyph_conditions_->AddOrCondition(cp_to_gid_['g'], 3);
    glyph_conditions_->AddOrCondition(cp_to_gid_['g'], 4);
    glyph_conditions_->AddOrCondition(cp_to_gid_['h'], 3);
    glyph_conditions_->AddOrCondition(cp_to_gid_['h'], 4);

    // Disjunctive on segments 2 and 3
    glyph_conditions_->AddOrCondition(cp_to_gid_['j'], 2);
    glyph_conditions_->AddOrCondition(cp_to_gid_['j'], 3);
  }

  hb_face_unique_ptr from_file(const char* filename) {
    auto loader = ift::common::TestFontLoader::Default().value();
    return loader->LoadFace(filename).value();
  }

  GlyphSet ToGlyphs(CodepointSet codepoints) {
    GlyphSet out;
    for (hb_codepoint_t cp : codepoints) {
      out.insert(cp_to_gid_[cp]);
    }
    return out;
  }

  glyph_id_t ToGlyph(hb_codepoint_t cp) { return cp_to_gid_.at(cp); }

  static size_t CombinedOrCacheSize(const GlyphGroupings& groupings) {
    return groupings.combined_or_cache_.size();
  }

  static size_t CombinedOrCacheHits(const GlyphGroupings& groupings) {
    return groupings.combined_or_cache_hits_;
  }

  hb_face_unique_ptr roboto_;
  std::shared_ptr<DataFileResolver> resolver;
  std::unique_ptr<GlyphClosureCache> closure_cache_;
  std::unique_ptr<RequestedSegmentationInformation>
      requested_segmentation_info_;

  std::vector<Segment> segments_;
  std::unique_ptr<GlyphConditionSet> glyph_conditions_;
  GlyphGroupings glyph_groupings_;
  GlyphGroupings glyph_groupings_simplification_;
  GlyphSet glyphs_to_group_;
  flat_hash_map<hb_codepoint_t, glyph_id_t> cp_to_gid_;
};

TEST_F(GlyphGroupingsTest, SimpleGrouping) {
  auto sc = glyph_groupings_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Condition map:
  // s0 -> {a, b}
  // s1 -> {c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s3 OR s4 -> {g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(0, 0), ToGlyphs({'a', 'b'})},
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({3, 4}, 0), ToGlyphs({'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, SegmentChange) {
  auto sc = glyph_groupings_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Now in the glyph condition set combine segments s1 into s0
  // the patch cominbation request
  GlyphConditionSet new_conditions(hb_face_get_glyph_count(roboto_.get()));

  // Exclusive glyphs for segment 0
  new_conditions.AddAndCondition(cp_to_gid_['a'], 0);
  new_conditions.AddAndCondition(cp_to_gid_['b'], 0);
  new_conditions.AddAndCondition(cp_to_gid_['c'], 0);
  new_conditions.AddAndCondition(cp_to_gid_['d'], 0);

  // Exclusive glyphs for segment 3
  new_conditions.AddAndCondition(cp_to_gid_['k'], 3);

  // Conjunctive on segments 2 and 3
  new_conditions.AddAndCondition(cp_to_gid_['e'], 2);
  new_conditions.AddAndCondition(cp_to_gid_['e'], 3);
  new_conditions.AddAndCondition(cp_to_gid_['f'], 2);
  new_conditions.AddAndCondition(cp_to_gid_['f'], 3);

  // Disjunctive on segments 3 and 4
  new_conditions.AddOrCondition(cp_to_gid_['g'], 3);
  new_conditions.AddOrCondition(cp_to_gid_['g'], 4);
  new_conditions.AddOrCondition(cp_to_gid_['h'], 3);
  new_conditions.AddOrCondition(cp_to_gid_['h'], 4);

  // Disjunctive on segments 2 and 3
  new_conditions.AddOrCondition(cp_to_gid_['j'], 2);
  new_conditions.AddOrCondition(cp_to_gid_['j'], 3);

  // Recompute the grouping
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    new_conditions, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Condition map:
  // s0 -> {a, b, c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s3 OR s4 -> {g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(0, 0),
       ToGlyphs({'a', 'b', 'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({3, 4}, 0), ToGlyphs({'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches) {
  auto sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Condition map:
  // s1 -> {c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s0 OR s3 OR s4 -> {a, b, g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({0, 3, 4}, 0),
       ToGlyphs({'a', 'b', 'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_WithSimpfliciation) {
  auto sc = glyph_groupings_simplification_.CombinePatches(ToGlyphs({'e'}),
                                                           ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_simplification_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Starting Condition map:
  // ...
  // if (s0) -> {a, b}
  // if (s2 AND s3) -> {e, f}
  // ...
  //
  // When combined with simplification it forms the disjunctive superset:
  //
  // if ((s0 OR s2) AND (s0 OR s3)) =simplifies=> if (s0 OR s2)
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k'})},
      {ActivationCondition::or_segments({3, 4}, 0), ToGlyphs({'g', 'h'})},
      {ActivationCondition::or_segments({0, 2}, 0),
       ToGlyphs({'a', 'b', 'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
  };

  ASSERT_EQ(expected, glyph_groupings_simplification_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_SimplificationCollision) {
  glyph_id_t gid_l = *FontHelper::GetNominalGlyph(roboto_.get(), 'l');
  cp_to_gid_['l'] = gid_l;

  glyphs_to_group_.insert(gid_l);
  glyph_conditions_->AddOrCondition(gid_l, 0);
  glyph_conditions_->AddOrCondition(gid_l, 2);

  auto sc = glyph_groupings_simplification_.CombinePatches(ToGlyphs({'e'}),
                                                           ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_simplification_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k'})},
      {ActivationCondition::or_segments({3, 4}, 0), ToGlyphs({'g', 'h'})},
      {ActivationCondition::or_segments({0, 2}, 0),
       ToGlyphs({'a', 'b', 'e', 'f', 'l'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
  };

  ASSERT_EQ(expected, glyph_groupings_simplification_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_SimplificationCollisionInvalidation) {
  glyph_id_t gid_l = *FontHelper::GetNominalGlyph(roboto_.get(), 'l');
  cp_to_gid_['l'] = gid_l;

  glyphs_to_group_.insert(gid_l);
  glyph_conditions_->AddOrCondition(gid_l, 0);
  glyph_conditions_->AddOrCondition(gid_l, 2);

  auto sc = glyph_groupings_simplification_.CombinePatches(ToGlyphs({'e'}),
                                                           ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_simplification_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Invalidate 'l' by calling GroupGlyphs with 'l' in the glyphs set.
  sc = glyph_groupings_simplification_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, ToGlyphs({'l'}), {});
  ASSERT_TRUE(sc.ok()) << sc;
}

TEST_F(GlyphGroupingsTest, CombinePatches_Invalidates) {
  // Form grouping without union's
  auto sc = glyph_groupings_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, {}, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // UnionPatches + GroupGlyphs() will automatically invalidate and then fix
  // the groupings as needed, so condition map should now be:
  // s1 -> {c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s0 OR s3 OR s4 -> {a, b, g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({0, 3, 4}, 0),
       ToGlyphs({'a', 'b', 'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_PartialUpdate) {
  // Form grouping without union's
  auto sc = glyph_groupings_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  // Now simulate a partial invalidation that intersects the merged patch
  // and see if grouping correctly reforms the full mapping. Invalidates:
  // s0 -> {a, b}
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, ToGlyphs({'a', 'b'}),
                                    {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Expected condition map:
  // s1 -> {c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s0 OR s3 OR s4 -> {a, b, g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({0, 3, 4}, 0),
       ToGlyphs({'a', 'b', 'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());

  // Do another partial invalidation this time on: s3 OR s4 -> {g, h}
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, ToGlyphs({'g', 'h'}),
                                    {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Groupings should still be the same.
  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_Noop) {
  auto sc = glyph_groupings_.CombinePatches(ToGlyphs({'a'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // The combination is a noop since it only combines things already in the
  // same patch. Expected condition map:
  // s0 -> {a, b}
  // s1 -> {c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s3 OR s4 -> {g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(0, 0), ToGlyphs({'a', 'b'})},
      {ActivationCondition::exclusive_segment(1, 0), ToGlyphs({'c', 'd'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({3, 4}, 0), ToGlyphs({'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_AffectsConjunction) {
  auto sc = glyph_groupings_.CombinePatches(ToGlyphs({'d'}), ToGlyphs({'e'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Condition map after merging 'd' and 'e':
  // 'd' is in s1.
  // 'e' is in s2 AND s3.
  // Resulting condition: (s1 OR s2) AND (s1 OR s3).
  // Glyphs: {c, d} U {e, f} = {c, d, e, f}.

  ActivationCondition merged_cond = ActivationCondition::composite_condition(
      {SegmentSet({1, 2}), SegmentSet({1, 3})}, 0);

  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(0, 0), ToGlyphs({'a', 'b'})},
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({3, 4}, 0), ToGlyphs({'g', 'h'})},
      {merged_cond, ToGlyphs({'c', 'd', 'e', 'f'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, CombinePatches_SegmentChanges) {
  auto sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Now in the glyph condition set combine segments s1 into s0
  // the patch cominbation request
  GlyphConditionSet new_conditions(hb_face_get_glyph_count(roboto_.get()));

  // Exclusive glyphs for segment 0
  new_conditions.AddAndCondition(cp_to_gid_['a'], 0);
  new_conditions.AddAndCondition(cp_to_gid_['b'], 0);
  new_conditions.AddAndCondition(cp_to_gid_['c'], 0);
  new_conditions.AddAndCondition(cp_to_gid_['d'], 0);

  // Exclusive glyphs for segment 3
  new_conditions.AddAndCondition(cp_to_gid_['k'], 3);
  new_conditions.AddAndCondition(cp_to_gid_['k'], 3);

  // Conjunctive on segments 2 and 3
  new_conditions.AddAndCondition(cp_to_gid_['e'], 2);
  new_conditions.AddAndCondition(cp_to_gid_['e'], 3);
  new_conditions.AddAndCondition(cp_to_gid_['f'], 2);
  new_conditions.AddAndCondition(cp_to_gid_['f'], 3);

  // Disjunctive on segments 3 and 4
  new_conditions.AddOrCondition(cp_to_gid_['g'], 3);
  new_conditions.AddOrCondition(cp_to_gid_['g'], 4);
  new_conditions.AddOrCondition(cp_to_gid_['h'], 3);
  new_conditions.AddOrCondition(cp_to_gid_['h'], 4);

  // Disjunctive on segments 2 and 3
  new_conditions.AddOrCondition(cp_to_gid_['j'], 2);
  new_conditions.AddOrCondition(cp_to_gid_['j'], 3);

  // Recompute the grouping
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    new_conditions,
                                    ToGlyphs({'a', 'b', 'c', 'd'}), {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Condition map:
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s0 OR s3 OR s4 -> {a, b, c, , d, g, h}
  node_hash_map<ActivationCondition, GlyphSet> expected = {
      {ActivationCondition::exclusive_segment(3, 0), ToGlyphs({'k', 'k'})},
      {ActivationCondition::and_segments({2, 3}, 0), ToGlyphs({'e', 'f'})},
      {ActivationCondition::or_segments({2, 3}, 0), ToGlyphs({'j'})},
      {ActivationCondition::or_segments({0, 3, 4}, 0),
       ToGlyphs({'a', 'b', 'c', 'd', 'g', 'h'})},
  };

  ASSERT_EQ(expected, glyph_groupings_.ConditionsAndGlyphs());
}

TEST_F(GlyphGroupingsTest, EqualityRespectsPatchCombination) {
  auto sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  GlyphGroupings other(hb_face_get_glyph_count(roboto_.get()));
  sc = other.GroupGlyphs(*requested_segmentation_info_, *glyph_conditions_,
                         glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // other does not have the same patch combinations and so should not be equal
  // to glyph_groupings_
  ASSERT_FALSE(glyph_groupings_ == other);

  sc = other.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok());

  sc = other.GroupGlyphs(*requested_segmentation_info_, *glyph_conditions_,
                         glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Now that combined patches matches they should be equal.
  ASSERT_TRUE(glyph_groupings_ == other);
}

TEST_F(GlyphGroupingsTest, ExclusiveGlyphsRespectsPatchCombinations) {
  auto sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'b'}));
  ASSERT_TRUE(sc.ok()) << sc;

  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Condition map:
  // s1 -> {c, d}
  // s3 -> {k}
  // s2 AND s3 -> {e, f}
  // s2 OR s3 -> {j}
  // s0 OR s3 OR s4 -> {a, b, g, h}

  ASSERT_EQ(glyph_groupings_.ExclusiveGlyphs(0), (GlyphSet{}));
  ASSERT_EQ(glyph_groupings_.ExclusiveGlyphs(1), ToGlyphs({'c', 'd'}));
  ASSERT_EQ(glyph_groupings_.ExclusiveGlyphs(2), (GlyphSet{}));
  ASSERT_EQ(glyph_groupings_.ExclusiveGlyphs(3), ToGlyphs({'k'}));
  ASSERT_EQ(glyph_groupings_.ExclusiveGlyphs(10), (GlyphSet{}));
}

TEST_F(GlyphGroupingsTest, IncrementalExclusiveConflict) {
  // Initial grouping for both
  auto sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                         *glyph_conditions_,
                                         {ToGlyph('a'), ToGlyph('b')}, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Incremental grouping for ONLY one of them
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, {ToGlyph('a')}, {});
  EXPECT_TRUE(sc.ok()) << sc;

  ActivationCondition expected = ActivationCondition::exclusive_segment(0, 0);

  ASSERT_EQ(glyph_groupings_.ConditionsAndGlyphs(),
            (node_hash_map<ActivationCondition, GlyphSet>{
                {expected, {ToGlyph('a'), ToGlyph('b')}}}));
}

TEST_F(GlyphGroupingsTest,
       CombinePatches_PreservesMatchingPrecombinationCondition) {
  // Add a new glyph 'z' with pre-combination condition s0 OR s1
  hb_font_t* font = hb_font_create(roboto_.get());
  glyph_id_t gid_z;
  hb_font_get_nominal_glyph(font, 'z', &gid_z);
  hb_font_destroy(font);

  glyphs_to_group_.insert(gid_z);
  glyph_conditions_->AddOrCondition(gid_z, 0);
  glyph_conditions_->AddOrCondition(gid_z, 1);

  // Initial grouping
  auto sc = glyph_groupings_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Merge s0 and s1. This will create combined condition s0 OR s1.
  sc = glyph_groupings_.CombinePatches(ToGlyphs({'a'}), ToGlyphs({'c'}));
  ASSERT_TRUE(sc.ok()) << sc;

  // Apply the merge.
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Trigger another merge that does NOT involve s0 or s1, which will cause
  // recomputation of combined patches.
  sc = glyph_groupings_.CombinePatches(ToGlyphs({'g'}), ToGlyphs({'j'}));
  ASSERT_TRUE(sc.ok()) << sc;

  // Apply the second merge. Only pass affected glyphs.
  sc = glyph_groupings_.GroupGlyphs(*requested_segmentation_info_,
                                    *glyph_conditions_,
                                    ToGlyphs({'g', 'h', 'j'}), {});
  ASSERT_TRUE(sc.ok()) << sc;

  // Check if 'z' is still in s0 OR s1.
  const ActivationCondition* condition =
      glyph_groupings_.GlyphToCondition(gid_z);
  ASSERT_NE(condition, nullptr);
  EXPECT_EQ(*condition, ActivationCondition::or_segments({0, 1}, 0));

  auto it = glyph_groupings_.ConditionsAndGlyphs().find(*condition);
  ASSERT_TRUE(it != glyph_groupings_.ConditionsAndGlyphs().end());
  EXPECT_TRUE(it->second.contains(gid_z));
}

TEST_F(GlyphGroupingsTest, CombinedOrCacheHitsPrunesAndInvalidates) {
  auto sc = glyph_groupings_.GroupGlyphs(
      *requested_segmentation_info_, *glyph_conditions_, glyphs_to_group_, {});
  ASSERT_TRUE(sc.ok()) << sc;
  EXPECT_EQ(CombinedOrCacheSize(glyph_groupings_), 0);
  EXPECT_EQ(CombinedOrCacheHits(glyph_groupings_), 0);

  // First combined group: s0 ({a, b}) U (s2 AND s3) ({e, f}).
  ASSERT_TRUE(
      glyph_groupings_.CombinePatches(ToGlyphs({'a'}), ToGlyphs({'e'})).ok());
  ASSERT_TRUE(glyph_groupings_
                  .GroupGlyphs(*requested_segmentation_info_,
                               *glyph_conditions_, {}, {})
                  .ok());
  EXPECT_EQ(CombinedOrCacheSize(glyph_groupings_), 1);
  EXPECT_EQ(CombinedOrCacheHits(glyph_groupings_), 0);

  // Second disjoint combined group: s1 ({c, d}) U (s3 OR s4) ({g, h}).
  // Recomputing combined conditions should reuse the cached result for the
  // unchanged first group.
  ASSERT_TRUE(
      glyph_groupings_.CombinePatches(ToGlyphs({'c'}), ToGlyphs({'g'})).ok());
  ASSERT_TRUE(glyph_groupings_
                  .GroupGlyphs(*requested_segmentation_info_,
                               *glyph_conditions_, {}, {})
                  .ok());
  EXPECT_EQ(CombinedOrCacheSize(glyph_groupings_), 2);
  EXPECT_EQ(CombinedOrCacheHits(glyph_groupings_), 1);

  ActivationCondition group_1 = ActivationCondition::composite_condition(
      {SegmentSet({0, 2}), SegmentSet({0, 3})}, 0);
  ActivationCondition group_2 = ActivationCondition::or_segments({1, 3, 4}, 0);
  EXPECT_EQ(glyph_groupings_.ConditionsAndGlyphs().at(group_1),
            ToGlyphs({'a', 'b', 'e', 'f'}));
  EXPECT_EQ(glyph_groupings_.ConditionsAndGlyphs().at(group_2),
            ToGlyphs({'c', 'd', 'g', 'h'}));

  // Merging the two groups together prunes the two obsolete cache entries so
  // only the single active combined group remains cached.
  ASSERT_TRUE(
      glyph_groupings_.CombinePatches(ToGlyphs({'a'}), ToGlyphs({'c'})).ok());
  ASSERT_TRUE(glyph_groupings_
                  .GroupGlyphs(*requested_segmentation_info_,
                               *glyph_conditions_, {}, {})
                  .ok());
  EXPECT_EQ(CombinedOrCacheSize(glyph_groupings_), 1);
  EXPECT_EQ(CombinedOrCacheHits(glyph_groupings_), 1);

  // Mutating a pre-combination condition clears the cache and recomputes the
  // combined condition from scratch with the updated pre-combination state.
  GlyphConditionSet updated_conditions(hb_face_get_glyph_count(roboto_.get()));
  updated_conditions.AddAndCondition(ToGlyph('a'), 0);
  updated_conditions.AddAndCondition(ToGlyph('b'), 0);
  // Move 'c' and 'd' from s1 to s0.
  updated_conditions.AddAndCondition(ToGlyph('c'), 0);
  updated_conditions.AddAndCondition(ToGlyph('d'), 0);
  updated_conditions.AddAndCondition(ToGlyph('k'), 3);
  updated_conditions.AddAndCondition(ToGlyph('e'), 2);
  updated_conditions.AddAndCondition(ToGlyph('e'), 3);
  updated_conditions.AddAndCondition(ToGlyph('f'), 2);
  updated_conditions.AddAndCondition(ToGlyph('f'), 3);
  updated_conditions.AddOrCondition(ToGlyph('g'), 3);
  updated_conditions.AddOrCondition(ToGlyph('g'), 4);
  updated_conditions.AddOrCondition(ToGlyph('h'), 3);
  updated_conditions.AddOrCondition(ToGlyph('h'), 4);
  updated_conditions.AddOrCondition(ToGlyph('j'), 2);
  updated_conditions.AddOrCondition(ToGlyph('j'), 3);

  ASSERT_TRUE(glyph_groupings_
                  .GroupGlyphs(*requested_segmentation_info_,
                               updated_conditions, ToGlyphs({'c', 'd'}), {})
                  .ok());
  // Cache was cleared on pre-combination invalidation, so hits did not
  // increase, and the newly merged condition omits s1.
  EXPECT_EQ(CombinedOrCacheHits(glyph_groupings_), 1);
  EXPECT_EQ(CombinedOrCacheSize(glyph_groupings_), 1);
  ActivationCondition expected_updated =
      ActivationCondition::or_segments({0, 3, 4}, 0);
  ASSERT_TRUE(
      glyph_groupings_.ConditionsAndGlyphs().contains(expected_updated));
  EXPECT_EQ(glyph_groupings_.ConditionsAndGlyphs().at(expected_updated),
            ToGlyphs({'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'}));
}

TEST_F(GlyphGroupingsTest, CombinedOrCacheWithSimplificationAndMove) {
  ASSERT_TRUE(glyph_groupings_simplification_
                  .GroupGlyphs(*requested_segmentation_info_,
                               *glyph_conditions_, glyphs_to_group_, {})
                  .ok());

  // First combined group under simplification: s0 U (s2 AND s3) -> s0 OR s2.
  ASSERT_TRUE(glyph_groupings_simplification_
                  .CombinePatches(ToGlyphs({'a'}), ToGlyphs({'e'}))
                  .ok());
  ASSERT_TRUE(glyph_groupings_simplification_
                  .GroupGlyphs(*requested_segmentation_info_,
                               *glyph_conditions_, {}, {})
                  .ok());
  EXPECT_EQ(CombinedOrCacheSize(glyph_groupings_simplification_), 1);
  EXPECT_EQ(CombinedOrCacheHits(glyph_groupings_simplification_), 0);

  // Move GlyphGroupings and verify cached pointers into
  // conditions_and_glyphs_pre_combination_ remain valid and hit on recompute.
  GlyphGroupings moved = std::move(glyph_groupings_simplification_);
  ASSERT_TRUE(moved.CombinePatches(ToGlyphs({'c'}), ToGlyphs({'g'})).ok());
  ASSERT_TRUE(moved
                  .GroupGlyphs(*requested_segmentation_info_,
                               *glyph_conditions_, {}, {})
                  .ok());
  EXPECT_EQ(CombinedOrCacheSize(moved), 2);
  EXPECT_EQ(CombinedOrCacheHits(moved), 1);
  EXPECT_EQ(moved.ConditionsAndGlyphs().at(
                ActivationCondition::or_segments({0, 2}, 0)),
            ToGlyphs({'a', 'b', 'e', 'f'}));
  EXPECT_EQ(moved.ConditionsAndGlyphs().at(
                ActivationCondition::or_segments({1, 3, 4}, 0)),
            ToGlyphs({'c', 'd', 'g', 'h'}));
}

}  // namespace ift::encoder
