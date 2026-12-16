#include "ift/encoder/closure_glyph_segmenter.h"

#include <memory>
#include <optional>
#include <utility>

#include "gtest/gtest.h"
#include "ift/common/bazel_data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"
#include "ift/common/try.h"
#include "ift/common/woff2.h"
#include "ift/config/auto_segmenter_config.h"
#include "ift/encoder/activation_condition.h"
#include "ift/encoder/candidate_merge.h"
#include "ift/encoder/compiler.h"
#include "ift/encoder/glyph_segmentation.h"
#include "ift/encoder/merge_strategy.h"
#include "ift/encoder/merger.h"
#include "ift/encoder/segmentation_context.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/woff2_patch_size_cache.h"
#include "ift/freq/bigram_probability_calculator.h"
#include "ift/freq/mock_probability_calculator.h"
#include "ift/freq/unicode_frequencies.h"
#include "ift/freq/unigram_probability_calculator.h"

using ift::config::DEP_GRAPH_ONLY;
using ift::config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION;
using ift::config::kDefaultNetworkCost;

using absl::btree_map;
using absl::StatusOr;
using ift::common::BazelDataFileResolver;
using ift::common::CodepointSet;
using ift::common::DataFileResolver;
using ift::common::FontData;
using ift::common::FontHelper;
using ift::common::hb_face_unique_ptr;
using ift::common::IntSet;
using ift::common::make_hb_face;
using ift::common::SegmentSet;
using ift::freq::MockProbabilityCalculator;
using ift::freq::ProbabilityBound;
using ift::freq::UnicodeFrequencies;
using ift::freq::UnigramProbabilityCalculator;
using ProbabilityProfile = ift::encoder::MergeStrategy::ProbabilityProfile;

namespace ift::encoder {

class ClosureGlyphSegmenterTest : public ::testing::Test {
 protected:
  ClosureGlyphSegmenterTest()
      : roboto(make_hb_face(nullptr)),
        noto_nastaliq_urdu(make_hb_face(nullptr)),
        noto_sans_jp(make_hb_face(nullptr)),
        resolver(*BazelDataFileResolver::CreateForTest()),

        segmenter(8, 8, DEP_GRAPH_ONLY, resolver),
        segmenter_dep_graph_only_with_simplification(
            8, 8, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION, resolver) {
    roboto = from_file("ift/common/testdata/Roboto-Regular.ttf");
    noto_nastaliq_urdu =
        from_file("ift/common/testdata/NotoNastaliqUrdu.subset.ttf");
    noto_sans_jp = from_file("ift/common/testdata/NotoSansJP-Regular.ttf");
  }

  hb_face_unique_ptr from_file(const char* filename) {
    auto loader = ift::common::TestFontLoader::Default().value();
    return loader->LoadFace(filename).value();
  }

  StatusOr<GlyphSegmentation> CodepointToGlyphSegments(
      hb_face_t* face, SubsetDefinition initial_segment,
      const std::vector<SubsetDefinition>& subset_definitions,
      std::optional<MergeStrategy> strategy = std::nullopt) const {
    return segmenter.CodepointToGlyphSegments(face, initial_segment,
                                              subset_definitions, strategy);
  }

  StatusOr<GlyphSegmentation> CodepointToGlyphSegments(
      hb_face_t* face, SubsetDefinition initial_segment,
      const std::vector<SubsetDefinition>& subset_definitions,
      btree_map<SegmentSet, MergeStrategy> merge_groups) const {
    return segmenter.CodepointToGlyphSegments(face, initial_segment,
                                              subset_definitions, merge_groups);
  }

  hb_face_unique_ptr roboto;
  hb_face_unique_ptr noto_nastaliq_urdu;
  hb_face_unique_ptr noto_sans_jp;

  std::shared_ptr<DataFileResolver> resolver;
  ClosureGlyphSegmenter segmenter;
  ClosureGlyphSegmenter segmenter_dep_graph_only_with_simplification;
};

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation) {
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'b'}, {'c'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid71 }
if (s0) then p0
if (s1) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_DefaultFeatures) {
  SubsetDefinition init;
  init.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));
  init.codepoints = {'a'};
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), init, {{'b'}, {'c'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'b'}, {'c'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  // ccmp is a default feature and is already included so should not show up in
  // the segmentation.
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid71 }
if (s0) then p0
if (s1) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, InitSegmentExpansion) {
  SubsetDefinition init;
  init.codepoints = {0x7528};
  auto segmentation =
      CodepointToGlyphSegments(noto_sans_jp.get(), init, {{0x2F64}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 0x2F64 and 0x7528 both map to the same glyph, the expectation is that
  // 0x2F64 get's pulled into the initial font.
  ASSERT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{0x2F64, 0x7528}));

  std::vector<SubsetDefinition> expected_segments = {{}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid8759 }
)");
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_DropsUneededSegment) {
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}, {'a'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // Initial processing sees 'a' is in the init font and clears the segment.
  std::vector<SubsetDefinition> expected_segments = {{'b'}, {'c'}, {}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  // Optional segment with 'a' isn't need as it's already included in the init,
  // so the segmentation shouldn't include anything for it.
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid71 }
if (s0) then p0
if (s1) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       SimpleSegmentation_DropsUneededSegment_DefaultFeature) {
  SubsetDefinition ccmp;
  ccmp.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}, ccmp});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'b'}, {'c'}, ccmp};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  // Optional segment with 'a' isn't need as it's already included in the init,
  // so the segmentation shouldn't include anything for it.
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid71 }
if (s0) then p0
if (s1) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, SegmentationWithPartialOverlap) {
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b', 'c'}, {'c', 'd'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'b', 'c'}, {'c', 'd'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid72 }
p2: { gid71 }
if (s0) then p0
if (s1) then p1
if ((s0 OR s1)) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, SegmentationWithFullOverlap) {
  auto segmentation = CodepointToGlyphSegments(roboto.get(), {'a'},
                                               {{'b', 'c'}, {'b', 'c'}, {'d'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'b', 'c'}, {'b', 'c'}, {'d'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid72 }
p1: { gid70, gid71 }
if (s2) then p0
if ((s0 OR s1)) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, SegmentationWithAdditionalConditionOverlap) {
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'f'}, {'i'}, {'f', 'i'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'f'}, {'i'}, {'f', 'i'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid74 }
p1: { gid77 }
p2: { gid444, gid446 }
if ((s0 OR s2)) then p0
if ((s1 OR s2)) then p1
if ((s0 OR s2) AND (s1 OR s2)) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, SegmentationWithFeatures) {
  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));

  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}, smcp});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'b'}, {'c'}, smcp};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid71 }
p2: { gid563 }
p3: { gid562 }
p4: { gid561 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s0 AND s2) then p3
if (s1 AND s2) then p4
)");
}

TEST_F(ClosureGlyphSegmenterTest, SegmentationWithFeatures_DontMergeFeatures) {
  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));

  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}, smcp},
                               MergeStrategy::Heuristic(10000));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'b', 'c'}, {}, smcp};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70, gid71 }
p1: { gid563 }
p2: { gid561, gid562 }
if (s0) then p0
if (s2) then p1
if (s0 AND s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       SegmentationWithFeatures_DontMergeFeatureToFeature) {
  SubsetDefinition c2sc;
  c2sc.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));
  SubsetDefinition dlig;
  dlig.feature_tags.insert(HB_TAG('d', 'l', 'i', 'g'));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {'f', 'F'}, {{'s'}, {'t'}, {'S'}, c2sc, dlig},
      MergeStrategy::Heuristic(10000));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'s', 't', 'S'}, {}, {}, c2sc, dlig};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid42, gid74 }
p0: { gid55, gid87, gid88 }
p1: { gid486 }
p2: { gid443 }
p3: { gid473 }
p4: { gid449 }
if (s0) then p0
if (s3) then p1
if (s4) then p2
if (s0 AND s3) then p3
if (s0 AND s4) then p4
)");
}

TEST_F(ClosureGlyphSegmenterTest, AndCondition) {
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{'f'}, {'i'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'f'}, {'i'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid74 }
p1: { gid77 }
p2: { gid444, gid446 }
if (s0) then p0
if (s1) then p1
if (s0 AND s1) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, OrCondition) {
  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {'a'}, {{0xc1}, {0x106}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{0xc1}, {0x106}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid37, gid640 }
p1: { gid39, gid700 }
p2: { gid117, gid169, gid667 }
if (s0) then p0
if (s1) then p1
if ((s0 OR s1)) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, MergeBase_ViaConditions) {
  // {e, f} is too small, the merger should select {i, l} to merge since
  // there is a dependency between these two. The result should have no
  // conditional patches since ligatures will have been brought into the merged
  // {e, f, i, l}
  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'd'}, {'e', 'f'}, {'j', 'k', 'm', 'n'}, {'i', 'l'}},
      MergeStrategy::Heuristic(370));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'd'}, {'e', 'f', 'i', 'l'}, {'j', 'k', 'm', 'n'}, {}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69, gid70, gid72 }
p1: { gid73, gid74, gid77, gid80, gid444, gid445, gid446, gid447 }
p2: { gid78, gid79, gid81, gid82 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, MergeBases) {
  // {e, f} is too smal, since no conditional patches exist it should merge with
  // the next available base which is {'j', 'k'}
  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'd'}, {'e', 'f'}, {'j', 'k'}, {'m', 'n', 'o', 'p'}},
      MergeStrategy::Heuristic(370));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'd'},
      {'e', 'f', 'j', 'k'},
      {},
      {'m', 'n', 'o', 'p'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69, gid70, gid72 }
p1: { gid73, gid74, gid78, gid79 }
p2: { gid81, gid82, gid83, gid84 }
if (s0) then p0
if (s1) then p1
if (s3) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, MergeBases_MaxSize) {
  // {e, f} is too small, since no conditional patches exist it will merge with
  // the next available base which is {'m', 'n', 'o', 'p'}. However that patch
  // is too large, so the next one {j, k} will actually be chosen.
  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'd'}, {'e', 'f'}, {'m', 'n', 'o', 'p'}, {'j', 'k'}},
      MergeStrategy::Heuristic(370, 700));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'd'}, {'e', 'f', 'j', 'k'}, {'m', 'n', 'o', 'p'}, {}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69, gid70, gid72 }
p1: { gid73, gid74, gid78, gid79 }
p2: { gid81, gid82, gid83, gid84 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, MixedAndOr) {
  auto segmentation = CodepointToGlyphSegments(roboto.get(), {'a'},
                                               {{'f', 0xc1}, {'i', 0x106}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'f', 0xc1}, {'i', 0x106}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid37, gid74, gid640 }
p1: { gid39, gid77, gid141, gid609, gid679, gid700 }
p2: { gid117, gid169, gid667 }
p3: { gid444, gid446 }
if (s0) then p0
if (s1) then p1
if ((s0 OR s1)) then p2
if (s0 AND s1) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest, DepGraphOnly_FindConditions) {
  auto segmentation = segmenter.CodepointToGlyphSegments(
      noto_nastaliq_urdu.get(), {},
      {{0x20}, {0x62a}, {0x62b}, {0x62c}, {0x62d}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid1 }
p1: { gid3, gid9, gid155 }
p2: { gid4, gid10, gid156 }
p3: { gid5, gid6, gid157 }
p4: { gid158 }
p5: { gid12, gid13, gid24, gid30, gid38, gid39, gid57, gid59, gid62, gid64, gid68, gid77, gid139, gid140, gid153 }
p6: { gid14, gid33, gid60, gid91, gid112, gid145, gid152, gid190, gid191 }
p7: { gid11 }
p8: { gid47, gid73, gid74, gid75, gid76, gid83, gid111, gid149 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s3) then p3
if (s4) then p4
if ((s1 OR s2)) then p5
if ((s3 OR s4)) then p6
if ((s1 OR s2) AND s3) then p7
if ((s1 OR s2) AND (s3 OR s4)) then p8
)");
}

TEST_F(ClosureGlyphSegmenterTest, DepGraphOnly_WithSimplification) {
  auto segmentation =
      segmenter_dep_graph_only_with_simplification.CodepointToGlyphSegments(
          noto_nastaliq_urdu.get(), {},
          {{0x20}, {0x62a}, {0x62b}, {0x62c}, {0x62d}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid1 }
p1: { gid3, gid9, gid155 }
p2: { gid4, gid10, gid156 }
p3: { gid5, gid6, gid11, gid157 }
p4: { gid158 }
p5: { gid12, gid13, gid24, gid30, gid38, gid39, gid57, gid59, gid62, gid64, gid68, gid77, gid139, gid140, gid153 }
p6: { gid14, gid33, gid47, gid60, gid73, gid74, gid75, gid76, gid83, gid91, gid111, gid112, gid145, gid149, gid152, gid190, gid191 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s3) then p3
if (s4) then p4
if ((s1 OR s2)) then p5
if ((s3 OR s4)) then p6
)");
}

TEST_F(ClosureGlyphSegmenterTest, FullRoboto_WithFeaturesAndDepGraph) {
  auto codepoints = FontHelper::ToCodepointsSet(roboto.get());

  uint32_t num_segments = 412;
  uint32_t per_group = codepoints.size() / num_segments;
  uint32_t remainder = codepoints.size() % num_segments;

  std::vector<SubsetDefinition> segments;
  int i = 0;
  SubsetDefinition segment;
  for (uint32_t cp : codepoints) {
    segment.codepoints.insert(cp);

    uint32_t group_size = per_group + (remainder > 0 ? 1 : 0);
    if (++i % group_size == 0) {
      segments.push_back(segment);
      segment.Clear();
      if (remainder > 0) {
        remainder--;
      }
    }
  }

  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  segments.push_back(smcp);

  auto dep_graph_only_segmentation = segmenter.CodepointToGlyphSegments(
      roboto.get(), {}, segments, MergeStrategy::Heuristic(4000, 12000));
  ASSERT_TRUE(dep_graph_only_segmentation.ok())
      << dep_graph_only_segmentation.status();
}

TEST_F(ClosureGlyphSegmenterTest, CostRequiresFrequencies) {
  UnicodeFrequencies frequencies;
  auto profile = ProbabilityProfile::Unigram(std::move(frequencies));
  ASSERT_TRUE(absl::IsInvalidArgument(profile.status())) << profile.status();
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_CostStrategy) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 95}, {{'b', 'b'}, 95}, {{'c', 'c'}, 95},
      {{'d', 'd'}, 95},  {{'e', 'e'}, 95}, {{'f', 'f'}, 90}, {{'g', 'g'}, 90},
      {{'h', 'h'}, 90},  {{'i', 'i'}, 90}, {{'j', 'j'}, 90}, {{'k', 'k'}, 5},
      {{'l', 'l'}, 5},   {{'m', 'm'}, 5},  {{'n', 'n'}, 5},  {{'o', 'o'}, 5}};

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'c', 'd', 'e'},
       {'f', 'g', 'h', 'i', 'j'},
       {'k', 'l', 'm', 'n', 'o'}},
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies))));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // It's expected that s0 and s1 are merged together to reduce network
  // overhead.
  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j'},
      {},
      {'k', 'l', 'm', 'n', 'o'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69, gid70, gid71, gid72, gid73, gid74, gid75, gid76, gid77, gid78, gid444, gid446 }
p1: { gid79, gid80, gid81, gid82, gid83 }
p2: { gid445, gid447 }
if (s0) then p0
if (s2) then p1
if (s0 AND s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       SimpleSegmentation_CostStrategy_GroupMinimums) {
  UnicodeFrequencies frequencies1{
      {{' ', ' '}, 100},
      // Everything unspecified defaults to a count of 1.
  };

  // Base line, nothing is merged
  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'c'}, {'f', 'g', 'h'}, {'k', 'l', 'm', 'n', 'o'}},
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies1)), 75, 3));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'k', 'l', 'm', 'n', 'o'}, {'a', 'b', 'c'}, {'f', 'g', 'h'}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid79, gid80, gid81, gid82, gid83 }
p1: { gid69, gid70, gid71 }
p2: { gid74, gid75, gid76 }
p3: { gid445, gid447 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s0 AND s2) then p3
)");

  // With higher group minimums the two smaller segments are merged together
  UnicodeFrequencies frequencies2{
      {{' ', ' '}, 100},
      // Everything unspecified defaults to a count of 1.
  };
  segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'c'}, {'f', 'g', 'h'}, {'k', 'l', 'm', 'n', 'o'}},
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies2)), 75, 5));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  expected_segments = {
      {'k', 'l', 'm', 'n', 'o'}, {'a', 'b', 'c', 'f', 'g', 'h'}, {}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid79, gid80, gid81, gid82, gid83 }
p1: { gid69, gid70, gid71, gid74, gid75, gid76 }
p2: { gid445, gid447 }
if (s0) then p0
if (s1) then p1
if (s0 AND s1) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, CustomOverhead_CostStrategy) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 95}, {{'b', 'b'}, 95}, {{'c', 'c'}, 95},
      {{'d', 'd'}, 95},  {{'e', 'e'}, 95}, {{'f', 'f'}, 90}, {{'g', 'g'}, 90},
      {{'h', 'h'}, 90},  {{'i', 'i'}, 90}, {{'j', 'j'}, 90}, {{'k', 'k'}, 5},
      {{'l', 'l'}, 5},   {{'m', 'm'}, 5},  {{'n', 'n'}, 5},  {{'o', 'o'}, 5}};

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a', 'b', 'c', 'd', 'e'},
       {'f', 'g', 'h', 'i', 'j'},
       {'k', 'l', 'm', 'n', 'o'}},
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 7500));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // Very high per request overhead incentivizes merging everything
  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n',
       'o'},
      {},
      {}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69, gid70, gid71, gid72, gid73, gid74, gid75, gid76, gid77, gid78, gid79, gid80, gid81, gid82, gid83, gid444, gid445, gid446, gid447 }
if (s0) then p0
)");
}

TEST_F(ClosureGlyphSegmenterTest, NonDisjointCodepoints) {
  UnicodeFrequencies frequencies{{{'a', 'a'}, 10}};
  auto s = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a', 'd'}, {'d', 'c'}},
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies))));
  ASSERT_FALSE(s.ok());
  EXPECT_EQ(s.status().code(), absl::StatusCode::kInvalidArgument)
      << s.status();
}

TEST_F(ClosureGlyphSegmenterTest, NonDisjointCodepoints_AcrossMergeGroups) {
  std::vector<SubsetDefinition> segments = {{'a', 'd'}, {'d', 'c'}};

  {
    UnicodeFrequencies freq1{{{'a', 'a'}, 10}, {{'d', 'd'}, 10}};
    UnicodeFrequencies freq2{{{'d', 'd'}, 10}, {{'c', 'c'}, 10}};
    btree_map<SegmentSet, MergeStrategy> merge_groups{
        {{0},
         MergeStrategy::CostBased(
             *ProbabilityProfile::Unigram(std::move(freq1)))},
        {{1},
         MergeStrategy::CostBased(
             *ProbabilityProfile::Unigram(std::move(freq2)))},
    };
    auto s = CodepointToGlyphSegments(roboto.get(), {}, segments, merge_groups);
    ASSERT_FALSE(s.ok());
    EXPECT_EQ(s.status().code(), absl::StatusCode::kInvalidArgument)
        << s.status();
  }

  {
    UnicodeFrequencies freq{{{'a', 'a'}, 10}, {{'d', 'd'}, 10}};
    btree_map<SegmentSet, MergeStrategy> merge_groups{
        {{0},
         MergeStrategy::CostBased(
             *ProbabilityProfile::Unigram(std::move(freq)))},
        {{1}, MergeStrategy::Heuristic(100)},
    };
    auto s = CodepointToGlyphSegments(roboto.get(), {}, segments, merge_groups);
    ASSERT_FALSE(s.ok());
    EXPECT_EQ(s.status().code(), absl::StatusCode::kInvalidArgument)
        << s.status();
  }

  {
    UnicodeFrequencies freq{{{'a', 'a'}, 10}, {{'d', 'd'}, 10}};
    btree_map<SegmentSet, MergeStrategy> merge_groups{
        {{0},
         MergeStrategy::CostBased(
             *ProbabilityProfile::Unigram(std::move(freq)))},
    };
    auto s = CodepointToGlyphSegments(roboto.get(), {}, segments, merge_groups);
    ASSERT_FALSE(s.ok());
    EXPECT_EQ(s.status().code(), absl::StatusCode::kInvalidArgument)
        << s.status();
  }
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_PatchMerge) {
  UnicodeFrequencies frequencies{
      {{'A', 'A'}, 1000},
      {{'C', 'C'}, 1000},
      {{0xC4, 0xC4}, 1},   /* Adieresis */
      {{0x10C, 0x10C}, 1}, /* Ccaron */
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);
  strategy.SetUsePatchMerges(true);

  auto segmentation =
      segmenter.CodepointToGlyphSegments(roboto.get(), {},
                                         {
                                             {'A'},
                                             {'C'},
                                             {0xC4},  /* Adieresis */
                                             {0x10C}, /* Ccaron */
                                         },
                                         strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'A'},
      {'C'},
      {0xC4},
      {0x10C},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid106, gid643 }
p1: { gid159, gid706 }
p2: { gid37, gid39 }
if (s2) then p0
if (s3) then p1
if ((s0 OR s1 OR s2 OR s3)) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_NoPatchMerge) {
  UnicodeFrequencies frequencies{
      {{'A', 'A'}, 1000},
      {{'C', 'C'}, 1000},
      {{0xC4, 0xC4}, 1},   /* Adieresis */
      {{0x10C, 0x10C}, 1}, /* Ccaron */
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);
  strategy.SetUsePatchMerges(false);

  auto segmentation =
      segmenter.CodepointToGlyphSegments(roboto.get(), {},
                                         {
                                             {'A'},
                                             {'C'},
                                             {0xC4},  /* Adieresis */
                                             {0x10C}, /* Ccaron */
                                         },
                                         strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'A'},
      {'C'},
      {0xC4},
      {0x10C},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid106, gid643 }
p1: { gid159, gid706 }
p2: { gid37 }
p3: { gid39 }
if (s2) then p0
if (s3) then p1
if ((s0 OR s2)) then p2
if ((s1 OR s3)) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_PatchMerge_MinGroupSize) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 1000},  {{'A', 'A'}, 1},
      {{'C', 'C'}, 1},     {{0xC1, 0xC1}, 1}, /* Aacute */
      {{0x106, 0x106}, 1},                    /* Cacute */
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 2);
  strategy.SetOptimizationCutoffFraction(0.0);
  strategy.SetUsePatchMerges(true);

  auto segmentation =
      segmenter.CodepointToGlyphSegments(roboto.get(), {},
                                         {
                                             {'A'},
                                             {'C'},
                                             {0xC1},  /* Aacute */
                                             {0x106}, /* Cacute */
                                         },
                                         strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'A'},
      {'C'},
      {0xC1},
      {0x106},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  // When min group size is 2, there's no merging done since merges are
  // unfavourable and the minimum is met.
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid37 }
p1: { gid39 }
p2: { gid117, gid169 }
p3: { gid640 }
p4: { gid700 }
if ((s0 OR s2)) then p0
if ((s1 OR s3)) then p1
if ((s2 OR s3)) then p2
if ((s0 OR s2) AND (s2 OR s3)) then p3
if ((s1 OR s3) AND (s2 OR s3)) then p4
)");

  // Now with min group size larger merges will be done to reach min group size
  strategy.SetMinimumGroupSize(3);
  segmentation = segmenter.CodepointToGlyphSegments(roboto.get(), {},
                                                    {
                                                        {'A'},
                                                        {'C'},
                                                        {0xC1},  /* Aacute */
                                                        {0x106}, /* Cacute */
                                                    },
                                                    strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();
  ASSERT_EQ(segmentation->Segments(), expected_segments);
  // Group size minimum is met for everything other than the last condition
  // which has no other candidates to merge with.
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid37, gid117, gid169 }
p1: { gid39, gid640 }
p2: { gid700 }
if ((s0 OR s2 OR s3)) then p0
if ((s1 OR s2 OR s3)) then p1
if ((s1 OR s3) AND (s2 OR s3)) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, PatchMerge_WithSimplification) {
  UnicodeFrequencies frequencies{
      {{0x62a, 0x62a}, 100},
      {{0x62b, 0x62b}, 10},
      {{0x62c, 0x62c}, 1},
      {{0x62d, 0x62d}, 1},
  };
  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);
  strategy.SetUsePatchMerges(true);

  auto segmentation = segmenter.CodepointToGlyphSegments(
      noto_nastaliq_urdu.get(), {}, {{0x62a}, {0x62b}, {0x62c}, {0x62d}},
      strategy);
  auto segmentation_with_simplification =
      segmenter_dep_graph_only_with_simplification.CodepointToGlyphSegments(
          noto_nastaliq_urdu.get(), {}, {{0x62a}, {0x62b}, {0x62c}, {0x62d}},
          strategy);

  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid3, gid9, gid155 }
p1: { gid4, gid10, gid156 }
p2: { gid5, gid6, gid14, gid33, gid60, gid91, gid112, gid145, gid152, gid157, gid158, gid190, gid191 }
p3: { gid12, gid13, gid24, gid30, gid38, gid39, gid57, gid59, gid62, gid64, gid68, gid77, gid139, gid140, gid153 }
p4: { gid11, gid47, gid73, gid74, gid75, gid76, gid83, gid111, gid149 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if ((s0 OR s1)) then p3
if ((s0 OR s1) AND s2) then p4
)");

  // With simplification there's no more composite conditions:
  ASSERT_EQ(segmentation_with_simplification->ToString(),
            R"(initial font: { gid0 }
p0: { gid3, gid9, gid155 }
p1: { gid4, gid10, gid156 }
p2: { gid5, gid6, gid11, gid14, gid33, gid47, gid60, gid73, gid74, gid75, gid76, gid83, gid91, gid111, gid112, gid145, gid149, gid152, gid157, gid158, gid190, gid191 }
p3: { gid12, gid13, gid24, gid30, gid38, gid39, gid57, gid59, gid62, gid64, gid68, gid77, gid139, gid140, gid153 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if ((s0 OR s1)) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_NoCostCutoff) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 1},
      {{'c', 'c'}, 1},
      {{'d', 'd'}, 1},
      // Pairs - setup so that b, c, d are always occuring together.
      {{'b', 'c'}, 1},
      {{'b', 'd'}, 1},
      {{'c', 'd'}, 1},
  };

  auto strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Bigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, std::move(strategy));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // No Optimization Cutoff, b, c, and d are merged
  // It's expected that s0 and s1 are merged together to reduce network
  // overhead.
  std::vector<SubsetDefinition> expected_segments = {
      {'a'},
      {'b', 'c', 'd'},
      {},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69 }
p1: { gid70, gid71, gid72 }
if (s0) then p0
if (s1) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, SimpleSegmentation_WithCostCutoff) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 1},
      {{'c', 'c'}, 1},
      {{'d', 'd'}, 1},
      // Pairs - setup so that b, c, d are always occuring together.
      {{'b', 'c'}, 1},
      {{'b', 'd'}, 1},
      {{'c', 'd'}, 1},
  };

  auto strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Bigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.05);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, std::move(strategy));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // With Optimization Cutoff, b, c, and d are not merged since
  // optimization is disabled for them.
  std::vector<SubsetDefinition> expected_segments = {
      {'a'},
      {'b'},
      {'c'},
      {'d'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69 }
p1: { gid70 }
p2: { gid71 }
p3: { gid72 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s3) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       SimpleSegmentation_WithCostCutoffAndMinGroup) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 1},
      {{'c', 'c'}, 1},
      {{'d', 'd'}, 1},
      // Pairs - setup so that b, c, d are always occuring together.
      {{'b', 'c'}, 1},
      {{'b', 'd'}, 1},
      {{'c', 'd'}, 1},
  };

  auto strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Bigram(std::move(frequencies)), 75, 2);
  strategy.SetOptimizationCutoffFraction(0.05);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, std::move(strategy));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // b, c, and d have optimization cutoff but will still be merged up to the
  // min group size of 2.
  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b'},
      {},
      {'c', 'd'},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69, gid70 }
p1: { gid71, gid72 }
if (s0) then p0
if (s2) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, TotalCost) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 95}, {{'b', 'b'}, 1},
      {{'c', 'c'}, 1},   {{'d', 'd'}, 50}, {{'e', 'e'}, 25},
  };
  auto calculator =
      std::make_shared<UnigramProbabilityCalculator>(std::move(frequencies));

  // Basic no segment case.
  GlyphSegmentation segmentation1({'a', 'b', 'c'}, {});
  auto sc = GlyphSegmentation::ConditionsToSegmentation({}, segmentation1);
  ASSERT_TRUE(sc.ok()) << sc;

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  std::vector<SegmentationCost> base_cost =
      *segmenter.TotalCosts(roboto.get(), segmentation1, {calculator});
  ASSERT_GT(base_cost[0].ift_init_cost, 1000);
  ASSERT_EQ(base_cost[0].ift_init_cost, base_cost[0].non_ift_total_cost);
  ASSERT_EQ(base_cost[0].ift_init_cost, base_cost[0].ideal_init_cost);
  ASSERT_EQ(base_cost[0].uncovered_ift_patch_cost, 0);

  // Add some patches
  GlyphSegmentation segmentation2({'a', 'b', 'c'}, {});
  sc = GlyphSegmentation::ConditionsToSegmentation(
      {
          {ActivationCondition::exclusive_segment(0, 0), {100, 101, 102}},
          {ActivationCondition::exclusive_segment(1, 0), {103, 104, 105}},
      },
      segmentation2);
  ASSERT_TRUE(sc.ok()) << sc;

  std::vector<SubsetDefinition> segments{
      {'d'},
      {'e'},
  };
  segmentation2.CopySegments(segments);

  std::vector<SegmentationCost> with_patches_cost =
      *segmenter.TotalCosts(roboto.get(), segmentation2, {calculator});
  ASSERT_GT(with_patches_cost[0].ift_patch_cost, base_cost[0].ift_patch_cost);
  ASSERT_LT(with_patches_cost[0].ideal_patch_cost,
            with_patches_cost[0].ift_patch_cost);
  ASSERT_EQ(with_patches_cost[0].uncovered_ift_patch_cost, 0);

  // Add uncovered segments ('f' and 'g' are not in frequencies).
  GlyphSegmentation segmentation3({'a', 'b', 'c'}, {});
  sc = GlyphSegmentation::ConditionsToSegmentation(
      {
          {ActivationCondition::exclusive_segment(0, 0), {100, 101, 102}},
          {ActivationCondition::exclusive_segment(2, 0), {103, 104}},
          {ActivationCondition::and_segments({0, 2}, 0), {105}},
          {ActivationCondition::and_segments({2, 3}, 0), {106, 107}},
      },
      segmentation3);
  ASSERT_TRUE(sc.ok()) << sc;

  std::vector<SubsetDefinition> segments3{
      {'d'},
      {'e'},
      {'f'},
      {'g'},
  };
  segmentation3.CopySegments(segments3);

  PatchSizeCacheImpl patch_sizer(roboto.get(), 11);
  double expected_uncovered_cost =
      (double)*patch_sizer.GetPatchSize({103, 104}) + kDefaultNetworkCost +
      (double)*patch_sizer.GetPatchSize({106, 107}) + kDefaultNetworkCost;

  std::vector<SegmentationCost> with_uncovered_cost =
      *segmenter.TotalCosts(roboto.get(), segmentation3, {calculator});
  ASSERT_EQ(with_uncovered_cost[0].uncovered_ift_patch_cost,
            expected_uncovered_cost);
}

TEST_F(ClosureGlyphSegmenterTest, TotalCost_MixedModeUsesCutMixedModeInitSubset) {
  hb_face_unique_ptr vf_face =
      from_file("ift/common/testdata/Roboto[wdth,wght].ttf");
  auto segmentation = segmenter.CodepointToGlyphSegments(
      vf_face.get(), {'a'}, {{'b'}, {'c'}}, MergeStrategy::None());
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();
  ASSERT_FALSE(segmentation->GidSegments().empty());

  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 50},
      {{'c', 'c'}, 25},
  };
  auto calculator =
      std::make_shared<UnigramProbabilityCalculator>(std::move(frequencies));

  auto costs = segmenter.TotalCosts(vf_face.get(), *segmentation, {calculator});
  ASSERT_TRUE(costs.ok()) << costs.status();

  auto expected_init = Compiler::CutMixedModeInitSubset(
      vf_face.get(), segmentation->InitialFontSegment(),
      segmentation->InitialFontGlyphClosure());
  ASSERT_TRUE(expected_init.ok()) << expected_init.status();
  auto expected_woff2 = ift::common::Woff2::EncodeWoff2(
      expected_init->str(), /*glyf_transform=*/true, 11);
  ASSERT_TRUE(expected_woff2.ok()) << expected_woff2.status();
  EXPECT_EQ((*costs)[0].ift_init_cost,
            static_cast<double>(expected_woff2->size()));

  auto table_keyed_only_size = CandidateMerge::Woff2SizeOf(
      vf_face.get(), segmentation->InitialFontSegment(), 11);
  ASSERT_TRUE(table_keyed_only_size.ok()) << table_keyed_only_size.status();
  EXPECT_NE((*costs)[0].ift_init_cost,
            static_cast<double>(*table_keyed_only_size));
}

TEST_F(ClosureGlyphSegmenterTest, TotalCost_SeparatedInitSubsetAndInitGlyphs) {
  glyph_id_t gid_a = FontHelper::GetNominalGlyph(roboto.get(), 'a').value();
  glyph_id_t gid_f = FontHelper::GetNominalGlyph(roboto.get(), 'f').value();
  glyph_id_t gid_i = FontHelper::GetNominalGlyph(roboto.get(), 'i').value();
  constexpr glyph_id_t gid_fi = 444;
  constexpr glyph_id_t gid_ffi = 446;

  auto calculator = std::make_unique<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {{{'a'}}, 0.99},
          {{{'f'}}, 0.65},
          {{{'i'}}, 0.65},
      });
  ProbabilityProfile profile(std::move(calculator));
  profile.init_font_merge_threshold = -10.0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);

  auto segmentation = segmenter.CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'f'}, {'i'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();
  ASSERT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{'a', 'f', 'i'}));
  ASSERT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_fi));

  std::shared_ptr<const freq::ProbabilityCalculator> eval_calc =
      std::make_shared<UnigramProbabilityCalculator>(UnicodeFrequencies{
          {{' ', ' '}, 100},
          {{'a', 'a'}, 99},
          {{'f', 'f'}, 65},
          {{'i', 'i'}, 65}});
  std::vector<SegmentationCost> costs =
      *segmenter.TotalCosts(roboto.get(), *segmentation, {eval_calc});

  FontData expected_init = *Compiler::CutMixedModeInitSubset(
      roboto.get(), segmentation->InitialFontSegment(),
      segmentation->InitialFontGlyphClosure());
  FontData expected_woff2 =
      *ift::common::Woff2::EncodeWoff2(expected_init.str(), true, 11);
  EXPECT_EQ(costs[0].ift_init_cost, static_cast<double>(expected_woff2.size()));

  ift::common::GlyphSet closured_gids = segmentation->InitialFontGlyphClosure();
  closured_gids.insert(gid_fi);
  closured_gids.insert(gid_ffi);
  FontData closured_init = *Compiler::CutMixedModeInitSubset(
      roboto.get(), segmentation->InitialFontSegment(), closured_gids);
  FontData closured_woff2 =
      *ift::common::Woff2::EncodeWoff2(closured_init.str(), true, 11);
  EXPECT_LT(costs[0].ift_init_cost, static_cast<double>(closured_woff2.size()));

  // Moving glyphs into InitialFontGlyphClosure() without promoting their
  // codepoints into InitialFontSegment() must still increase ift_init_cost.
  GlyphSegmentation notdef_only({}, {0});
  GlyphSegmentation moved_outlines_only({}, {0, gid_a, gid_f, gid_i});
  double notdef_init_cost =
      segmenter.TotalCosts(roboto.get(), notdef_only, {eval_calc})
          ->at(0)
          .ift_init_cost;
  double moved_init_cost =
      segmenter.TotalCosts(roboto.get(), moved_outlines_only, {eval_calc})
          ->at(0)
          .ift_init_cost;
  FontData moved_data = *Compiler::CutMixedModeInitSubset(
      roboto.get(), moved_outlines_only.InitialFontSegment(),
      moved_outlines_only.InitialFontGlyphClosure());
  FontData moved_woff2 =
      *ift::common::Woff2::EncodeWoff2(moved_data.str(), true, 11);
  EXPECT_EQ(moved_init_cost, static_cast<double>(moved_woff2.size()));
  EXPECT_GT(moved_init_cost, notdef_init_cost);
}

TEST_F(ClosureGlyphSegmenterTest, NoGlyphSegments_CostMerging) {
  // This test sets up a case where a segment ends up with no glyphs
  // because the glyphs for it are part of a disjunctive condition
  // In this case these segments should be effectively disabled for the
  // analysis and final output.

  UnicodeFrequencies frequencies{
      {{'A', 'A'}, 1000},
      {{'C', 'C'}, 1000},
      {{0x106, 0x106}, 1}, /* Cacute */
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);
  strategy.SetUsePatchMerges(false);

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'A'},
                                                   {'C'},
                                                   {0x106}, /* Cacute */
                                               },
                                               strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // The initial conditions are:
  // {A} -> p0
  // {B} -> p1
  // {C, Cacute} -> p2
  std::vector<SubsetDefinition> expected_segments = {
      {'A'},
      {'C'},
      {0x106},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid37 }
p1: { gid117, gid169, gid700 }
p2: { gid39 }
p3: { gid640 }
if (s0) then p0
if (s2) then p1
if ((s1 OR s2)) then p2
if (s0 AND s2) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest, InitNoGlyphSegments_CostMerging) {
  // This test sets up a case where a segment ends up with no glyphs
  // because the glyphs for it are already part of the init font.
  // In this case these segments should be effectively disabled for the
  // analysis and final output.

  UnicodeFrequencies frequencies{
      {{'A', 'A'}, 100},
      {{'B', 'B'}, 100},
      {{'C', 'C'}, 100},
  };

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {0x106 /* Cacute */},
      {
          {'A'},
          {'B'},
          {'C'},
      },
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies))));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // It's expected that s0 and s1 are merged together to reduce network
  // overhead.
  std::vector<SubsetDefinition> expected_segments = {
      {'A', 'B'},
      {},
      {},  // C glyph was already pulled in to the init font, so no merge
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  // And it shouldn't be present in the segmenation conditions,
  // so no s2 should appear in the conditions.
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid39, gid117, gid169, gid700 }
p0: { gid37, gid38, gid640 }
if (s0) then p0
)");
}

TEST_F(ClosureGlyphSegmenterTest, InitFontMerging) {
  // In this test we enable merging of segments into the init font
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 100},
      {{'b', 'b'}, 50},
      {{'c', 'c'}, 50},
      {{'d', 'd'}, 100},

      // b and c co-occur
      {{'b', 'c'}, 50},
  };

  auto profile = *ProbabilityProfile::Bigram(std::move(frequencies));
  profile.init_font_merge_threshold = -75;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'d'}, {'b'}, {'c'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  //  'a' and 'd' will be moved to the init font, leaving only two segments 'b',
  //  'c'
  std::vector<SubsetDefinition> expected_segments = {
      {},
      {},
      {'b', 'c'},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69, gid72 }
p0: { gid70, gid71 }
if (s2) then p0
)");
}

TEST_F(ClosureGlyphSegmenterTest, InitFontMerging_WithProbabilityThreshold) {
  // In this test we enable merging of segments into the init font
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 100},
      {{'b', 'b'}, 97},
      {{'c', 'c'}, 97},
      {{'d', 'd'}, 97},

      // b and c co-occur
      {{'b', 'c'}, 97},
  };

  auto profile = *ProbabilityProfile::Bigram(std::move(frequencies));
  profile.init_font_merge_threshold = -75;
  profile.init_font_merge_probability_threshold = 0.98;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'d'}, {'b'}, {'c'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 'a' will be moved to the init font, leaving the other segments
  // to be merged together.
  std::vector<SubsetDefinition> expected_segments = {
      {},
      {'b', 'c', 'd'},
      {},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid70, gid71, gid72 }
if (s1) then p0
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_DisjunctiveCheckedIndividually) {
  UnicodeFrequencies frequencies{
      {{'A', 'A'}, 100},
      {{'C', 'C'}, 100},
      {{'B', 'B'}, 1},
      {{0x106, 0x106}, 1},  // Cacute
  };

  auto profile = *ProbabilityProfile::Bigram(std::move(frequencies));
  profile.init_font_merge_threshold = -75;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'A'}, {'B'}, {'C'}, {0x106}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  /*
  Before Merge:
  initial font: { gid0 }
  p0: { gid37 }
  p1: { gid38 }
  p2: { gid117, gid700 }
  p3: { gid39 } # this is the 'C' glyph
  if (s0) then p0
  if (s2) then p1
  if (s3) then p2
  if ((s1 OR s3)) then p3

  The init move should check and move C individually despite it not
  having it's own exclusive patch (due to it being in a disjunctive condition).
  A stays active because (s0 AND s3) still references it.
  Cacute will not be moved since it's low probability.
  */
  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{'A', 'C'}));
  std::vector<SubsetDefinition> expected_segments = {{'A'}, {}, {'B'}, {0x106}};
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid37, gid39 }
p0: { gid38 }
p1: { gid117, gid169, gid700 }
p2: { gid640 }
if (s2) then p0
if (s3) then p1
if (s0 AND s3) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, InitFontMerging_CommonGlyphs) {
  UnicodeFrequencies frequencies{
      {{'A', 'A'}, 1},
      {{'C', 'C'}, 1},
      {{0x106, 0x106}, 100},  // Cacute (contains C glyph)
  };

  auto profile = *ProbabilityProfile::Unigram(std::move(frequencies));
  profile.init_font_merge_threshold = -75;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{0x106}, {'A'}, {'C'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{0x106, 'C'}));
  // s0 (0x106) stays active for (s0 AND s1), while s2 ('C') has no remaining
  // patches and is cleared.
  std::vector<SubsetDefinition> expected_segments = {
      {0x106},
      {'A'},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid39, gid117, gid169, gid700 }
p0: { gid37 }
p1: { gid640 }
if (s1) then p0
if (s0 AND s1) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, MultipleMergeGroups) {
  UnicodeFrequencies group1_freq{
      {{' ', ' '}, 100}, {{'a', 'a'}, 100}, {{'b', 'b'}, 100}, {{'c', 'c'}, 95},
      {{'d', 'd'}, 95},  {{'e', 'e'}, 5},   {{'f', 'f'}, 5},   {{'o', 'o'}, 5}};

  UnicodeFrequencies group2_freq{
      {{' ', ' '}, 100}, {{'g', 'g'}, 100}, {{'h', 'h'}, 90},
      {{'i', 'i'}, 90},  {{'j', 'j'}, 90},  {{'k', 'k'}, 5},
      {{'l', 'l'}, 5},   {{'m', 'm'}, 5},   {{'n', 'n'}, 5},
  };

  // {a} is shared
  // {b, g} is ungrouped
  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0, 2, 3, 4, 5, 14},
       MergeStrategy::CostBased(
           *ProbabilityProfile::Unigram(std::move(group1_freq)), 75, 1)},
      {{0, 7, 8, 9, 10, 11, 12, 13},
       MergeStrategy::CostBased(
           *ProbabilityProfile::Unigram(std::move(group2_freq)), 75, 2)},
  };

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {{'a'},
                                                {'b'},
                                                {'c'},
                                                {'d'},
                                                {'e'},
                                                {'f'},
                                                {'g'},
                                                {'h'},
                                                {'i'},
                                                {'j'},
                                                {'k'},
                                                {'l'},
                                                {'m'},
                                                {'n'},
                                                {'o'}},
                                               merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      // Group 1
      {'c', 'd'},
      {},
      {'e'},
      {'f'},
      {'o'},
      // Group 2
      {'h', 'i', 'j'},
      {},
      {},
      {'k', 'l'},
      {},
      {'m', 'n'},
      {},
      // Shared
      {'a'},
      // Ungrouped
      {'b'},
      {'g'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid71, gid72 }
p1: { gid73 }
p2: { gid74 }
p3: { gid83 }
p4: { gid76, gid77, gid78 }
p5: { gid79, gid80 }
p6: { gid81, gid82 }
p7: { gid69 }
p8: { gid70 }
p9: { gid75 }
p10: { gid444, gid446 }
p11: { gid445, gid447 }
if (s0) then p0
if (s2) then p1
if (s3) then p2
if (s4) then p3
if (s5) then p4
if (s8) then p5
if (s10) then p6
if (s12) then p7
if (s13) then p8
if (s14) then p9
if (s3 AND s5) then p10
if (s3 AND s8) then p11
)");
}

TEST_F(ClosureGlyphSegmenterTest, MultipleMergeGroups_InitFontMove) {
  UnicodeFrequencies group1_freq{
      {{' ', ' '}, 100}, {{'a', 'a'}, 100}, {{'b', 'b'}, 100}, {{'c', 'c'}, 95},
      {{'d', 'd'}, 95},  {{'e', 'e'}, 5},   {{'f', 'f'}, 5},   {{'o', 'o'}, 5}};

  UnicodeFrequencies group2_freq{
      {{' ', ' '}, 100}, {{'g', 'g'}, 100}, {{'h', 'h'}, 90},
      {{'i', 'i'}, 90},  {{'j', 'j'}, 90},  {{'k', 'k'}, 5},
      {{'l', 'l'}, 4},   {{'m', 'm'}, 3},   {{'n', 'n'}, 2},
  };

  // {a} is shared
  // {b, g} is ungrouped
  auto profile1 = *ProbabilityProfile::Unigram(std::move(group1_freq));
  profile1.init_font_merge_threshold = -70;
  MergeStrategy s1 = MergeStrategy::CostBased(std::move(profile1), 75, 1);
  s1.SetOptimizationCutoffFraction(0.50);

  // No init font merging for this profile.
  auto profile2 = *ProbabilityProfile::Unigram(std::move(group2_freq));
  MergeStrategy s2 = MergeStrategy::CostBased(std::move(profile2), 75, 2);

  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0, 1, 2, 3, 4, 5, 6}, s1},
      {{0, 1, 7, 8, 9, 10, 11, 12, 13, 14}, s2},
  };

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {{'a'},
                                                {'b'},
                                                {'c'},
                                                {'d'},
                                                {'e'},
                                                {'f'},
                                                {'g'},
                                                {'h'},
                                                {'i'},
                                                {'j'},
                                                {'k'},
                                                {'l'},
                                                {'m'},
                                                {'n'},
                                                {'o'}},
                                               merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // Only segments from the groups that set a threshold are eligible to be moved
  // to the init font. so {g, h, i} will not be moved despite otherwise being
  // good candidates. Segments that appear in more than one merge group (ie, s0,
  // s1) are still candidates to be moved to the init font.
  std::vector<SubsetDefinition> expected_segments = {
      // Group 1
      {},  // c
      {},  // d
      {'e'},
      {'f'},
      {'g'},
      // Group 2
      {'h', 'i', 'j'},
      {},  // i
      {},  // j
      {'k', 'l'},
      {},  // l
      {'m', 'n'},
      {},  // n
      {'o'},
      // Shared
      {},  // a
      {},  // b
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69, gid70, gid71, gid72 }
p0: { gid73 }
p1: { gid74 }
p2: { gid75 }
p3: { gid76, gid77, gid78 }
p4: { gid79, gid80 }
p5: { gid81, gid82 }
p6: { gid83 }
p7: { gid444, gid446 }
p8: { gid445, gid447 }
if (s2) then p0
if (s3) then p1
if (s4) then p2
if (s5) then p3
if (s8) then p4
if (s10) then p5
if (s12) then p6
if (s3 AND s5) then p7
if (s3 AND s8) then p8
)");
}

TEST_F(ClosureGlyphSegmenterTest, MultipleProfiles_InitFontMove) {
  UnicodeFrequencies freq1{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 100},
      {{'b', 'b'}, 100},
  };

  UnicodeFrequencies freq2{
      {{' ', ' '}, 100},
      {{'b', 'b'}, 100},
      {{'c', 'c'}, 100},
  };

  auto profile = *ProbabilityProfile::Unigram(std::move(freq1));
  profile.init_font_merge_threshold = -70;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);
  strategy.AddProbabilityProfile(
      *ProbabilityProfile::Unigram(std::move(freq2)));

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {{'a'}, {'b'}, {'c'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 'a' and 'b' move to initial font because profile 1 configured the
  // threshold. 'c' does not move because profile 2 has no threshold configured.
  std::vector<SubsetDefinition> expected_segments = {
      {},     // 'a' (moved to init font)
      {},     // 'b' (moved to init font)
      {'c'},  // remains as patch
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest, MultipleProfiles_BothHaveInitFontThreshold) {
  UnicodeFrequencies freq1{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 100},
      {{'b', 'b'}, 100},
  };

  UnicodeFrequencies freq2{
      {{' ', ' '}, 100},
      {{'b', 'b'}, 100},
      {{'c', 'c'}, 100},
      {{'d', 'd'}, 5},
  };

  auto profile = *ProbabilityProfile::Unigram(std::move(freq1));
  profile.init_font_merge_threshold = -70;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);
  strategy.AddProbabilityProfile(ProbabilityProfile(
      std::make_shared<ift::freq::UnigramProbabilityCalculator>(
          std::move(freq2)),
      -70));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 'a' and 'b' move to initial font via profile 1.
  // 'c' moves to initial font via profile 2.
  // 'd' does not move because its probability is low in profile 2.
  std::vector<SubsetDefinition> expected_segments = {
      {},     // 'a' (moved to init font)
      {},     // 'b' (moved to init font)
      {},     // 'c' (moved to init font)
      {'d'},  // remains as patch
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

// Segment ordering within a merge group uses the average probability across
// all of the strategies calculators.
TEST_F(ClosureGlyphSegmenterTest, MultipleProfiles_SegmentOrdering) {
  UnicodeFrequencies freq1{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 60},
      {{'b', 'b'}, 50},
      {{'c', 'c'}, 1},
  };

  // 'a' is not present in this data set, so it has a probability of 0 here.
  UnicodeFrequencies freq2{
      {{' ', ' '}, 100},
      {{'b', 'b'}, 50},
      {{'c', 'c'}, 1},
  };

  // Network overhead of 0 means no merges will be selected, so the resulting
  // segment order is purely the result of the segment ordering.
  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq1)), 0, 1);
  strategy.AddProbabilityProfile(
      *ProbabilityProfile::Unigram(std::move(freq2)));

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {{'a'}, {'b'}, {'c'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // Average probabilities are: 'a' = 0.30, 'b' = 0.50, 'c' = 0.01, so 'b' is
  // ordered ahead of 'a'. Note: if only the first calculator was considered
  // 'a' (0.60) would have been placed first.
  std::vector<SubsetDefinition> expected_segments = {
      {'b'},
      {'a'},
      {'c'},
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

// The optimization cutoff is computed against the cost summed across all of
// the strategies calculators, so a segment which contributes significant cost
// under any one calculator stays above the cutoff.
TEST_F(ClosureGlyphSegmenterTest, MultipleProfiles_OptimizationCutoff) {
  // Matches the data used by SimpleSegmentation_WithCostCutoff: 'b', 'c', and
  // 'd' are rare, and always occur together.
  UnicodeFrequencies freq1{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 1},
      {{'c', 'c'}, 1},
      {{'d', 'd'}, 1},
      // Pairs - setup so that b, c, d are always occuring together.
      {{'b', 'c'}, 1},
      {{'b', 'd'}, 1},
      {{'c', 'd'}, 1},
  };

  // In this data set 'b', 'c', and 'd' are common (and still always occur
  // together), while 'a' is not present at all.
  UnicodeFrequencies freq2{
      {{' ', ' '}, 100}, {{'b', 'b'}, 50}, {{'c', 'c'}, 50}, {{'d', 'd'}, 50},
      {{'b', 'c'}, 50},  {{'b', 'd'}, 50}, {{'c', 'd'}, 50},
  };

  auto strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Bigram(std::move(freq1)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.05);
  strategy.AddProbabilityProfile(*ProbabilityProfile::Bigram(std::move(freq2)));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, std::move(strategy));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 'b', 'c', and 'd' account for a significant fraction of the total cost
  // once the second calculator is included, so unlike
  // SimpleSegmentation_WithCostCutoff they are not cutoff and are merged
  // together.
  std::vector<SubsetDefinition> expected_segments = {
      {'a'},
      {'b', 'c', 'd'},
      {},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid69 }
p1: { gid70, gid71, gid72 }
if (s0) then p0
if (s1) then p1
)");
}

// Candidate selection (including inert candidate pruning) operates on
// aggregate probabilities, so a pair of segments which are only used by the
// second calculator are still considered for, and selected as, merges.
TEST_F(ClosureGlyphSegmenterTest, MultipleProfiles_MergesWithinEachCalculator) {
  UnicodeFrequencies freq1{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 95},
  };

  UnicodeFrequencies freq2{
      {{' ', ' '}, 100},
      {{'c', 'c'}, 95},
      {{'d', 'd'}, 95},
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq1)), 75, 1);
  strategy.AddProbabilityProfile(
      *ProbabilityProfile::Unigram(std::move(freq2)));

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 'c' and 'd' have a probability of zero under the first calculator, but
  // are still merged since candidate pruning considers all calculators.
  // Merges are not made across the two calculators since a shared patch would
  // be loaded by both.
  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b'},
      {},
      {'c', 'd'},
      {},
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest, MultipleMergeGroups_CompositesRespectGroups) {
  UnicodeFrequencies group1_freq{
      {{' ', ' '}, 100},
      {{'f', 'f'}, 100},
      {{'g', 'g'}, 5},
  };

  UnicodeFrequencies group2_freq{
      {{' ', ' '}, 100},
      {{'i', 'i'}, 100},
      {{'j', 'j'}, 5},
  };

  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0, 1},
       MergeStrategy::CostBased(
           *ProbabilityProfile::Unigram(std::move(group1_freq)), 75, 1)},
      {{2, 3},
       MergeStrategy::CostBased(
           *ProbabilityProfile::Unigram(std::move(group2_freq)), 75, 1)},
  };

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'f'},
                                                   {'g'},
                                                   {'i'},
                                                   {'j'},
                                               },
                                               merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // f + i would normally be a good merge, but here it's skipped since it
  // spans merge groups.
  std::vector<SubsetDefinition> expected_segments = {
      // Group 1
      {'f'},
      {'g'},
      {'i'},
      {'j'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid74 }
p1: { gid75 }
p2: { gid77 }
p3: { gid78 }
p4: { gid444, gid446 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s3) then p3
if (s0 AND s2) then p4
)");
}

TEST_F(ClosureGlyphSegmenterTest, MultipleMergeGroups_Heuristic) {
  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0, 1}, MergeStrategy::Heuristic(10000)},
      {{2, 3}, MergeStrategy::Heuristic(10000)},
  };

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'f'},
                                                   {'g'},
                                                   {'i'},
                                                   {'j'},
                                               },
                                               merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // f + i would normally be a good merge, but here it's skipped since it
  // spans merge groups.
  std::vector<SubsetDefinition> expected_segments = {
      // Group 1
      {'f', 'g'},
      {},
      {'i', 'j'},
      {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid74, gid75 }
p1: { gid77, gid78 }
p2: { gid444, gid446 }
if (s0) then p0
if (s2) then p1
if (s0 AND s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, CompositeMerge_Cutoff) {
  UnicodeFrequencies freq{
      {{' ', ' '}, 100}, {{'g', 'g'}, 100}, {{'j', 'j'}, 100},
      {{'f', 'f'}, 99},  {{'i', 'i'}, 99},
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.50);
  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'f'},
                                                   {'g'},
                                                   {'i'},
                                                   {'j'},
                                               },
                                               std::move(strategy));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      // Group 1
      {'g', 'j'},
      {},
      {'f'},
      {'i'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid75, gid78 }
p1: { gid74 }
p2: { gid77 }
p3: { gid444, gid446 }
if (s0) then p0
if (s2) then p1
if (s3) then p2
if (s2 AND s3) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest, ConjunctiveAdditionalConditions) {
  // This test sets up a scenario where a conjunctive condition is subject to
  // additional conditions which are uncovered by a merge. It ensures that the
  // uncovered additional conditions are appropriately handled.

  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  smcp.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {0xE4},
                                               {
                                                   {0xD6},  // Ö
                                                   {0xF6},  // ö
                                                   smcp,
                                               },
                                               MergeStrategy::None());

  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69, gid106, gid670 }
p0: { gid51, gid660 }
p1: { gid83, gid687 }
p2: { gid563, gid822 }
p3: { gid477, gid839 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if ((s0 OR s1) AND s2) then p3
)");

  // Rerun segmentation with merging of Ö and ö allowed, should now get
  // the true condition.
  UnicodeFrequencies frequencies{
      {{0xD6, 0xD6}, 100},  // Ö
      {{0xF6, 0xF6}, 100},  // ö
  };
  segmentation = CodepointToGlyphSegments(
      roboto.get(), {0xE4},
      {
          {0xD6},  // Ö
          {0xF6},  // ö
          smcp,
      },
      {
          {{0, 1},
           MergeStrategy::CostBased(
               *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 3)},
          {{2}, MergeStrategy::None()},
      });
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69, gid106, gid670 }
p0: { gid51, gid83, gid660, gid687 }
p1: { gid563, gid822 }
p2: { gid477, gid839 }
if (s0) then p0
if (s2) then p1
if (s0 AND s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest, MultipleMergeGroups_PreGrouping) {
  UnicodeFrequencies freq{
      {{' ', ' '}, 100}, {{'d', 'd'}, 100}, {{'a', 'a'}, 60}, {{'e', 'e'}, 30},
      {{'b', 'b'}, 29},  {{'f', 'f'}, 28},  {{'c', 'c'}, 10}, {{'g', 'g'}, 9},
      {{'h', 'h'}, 5},   {{'i', 'i'}, 1},  // 8
  };

  MergeStrategy costs = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq)), 0, 1);
  costs.SetPreClosureProbabilityThreshold(0.55);
  costs.SetPreClosureGroupSize(3);

  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0, 1, 2, 3, 4, 5, 6, 7, 8}, costs},
      {{7, 8}, MergeStrategy::Heuristic(1)},
  };

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'a'},
                                                   {'b'},
                                                   {'c'},
                                                   {'d'},
                                                   {'e'},
                                                   {'f'},
                                                   {'g'},
                                                   {'h'},
                                                   {'i'},
                                               },
                                               merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // d, a are above the pregrouping threshold so aren't grouped.
  // e, b, f, c, and g are below so are grouped into sets of 3.
  // h, i are shared between merge groups so don't participate in pregrouping.
  std::vector<SubsetDefinition> expected_segments = {
      // Group 1
      {'d'},
      {'a'},
      {'e', 'b', 'f'},  // pre merge
      {'c', 'g'},       // pre merge
      // Shared
      {'h'},
      {'i'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
  ASSERT_EQ(segmentation->ToString(),
            R"(initial font: { gid0 }
p0: { gid72 }
p1: { gid69 }
p2: { gid70, gid73, gid74 }
p3: { gid71, gid75 }
p4: { gid76 }
p5: { gid77 }
p6: { gid444, gid446 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
if (s3) then p3
if (s4) then p4
if (s5) then p5
if (s2 AND s5) then p6
)");
}

TEST_F(ClosureGlyphSegmenterTest, InitFontMergingAndFindConditions) {
  // In this test we enable merging of segments into the init font
  UnicodeFrequencies frequencies{
      /* s0 */ {{0x20, 0x20}, 1000},
      /* s1 */ {{0x62a, 0x62a}, 1000},
      /* s2 */ {{0x62b, 0x62b}, 1000},
      /* s3 */ {{0x62c, 0x62c}, 1},
      /* s4 */ {{0x62d, 0x62d}, 1},
  };

  auto profile = *ProbabilityProfile::Bigram(std::move(frequencies));
  profile.init_font_merge_threshold = -75;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile));

  auto segmentation = CodepointToGlyphSegments(
      noto_nastaliq_urdu.get(), {},
      {{0x20}, {0x62a}, {0x62b}, {0x62c}, {0x62d}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // s0, s1, and s2 promote to the initial font segment. s0 has no remaining
  // patches and is cleared, while s1 and s2 still participate in unmoved
  // joining conditions and stay separate from s3 + s4 (which have exclusive
  // patches and merge to reach min_group_size = 4).
  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{0x20, 0x62a, 0x62b}));
  std::vector<SubsetDefinition> expected_segments = {
      {}, {0x62a}, {0x62b}, {0x62c, 0x62d}, {},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  ASSERT_EQ(
      segmentation->ToString(),
      R"(initial font: { gid0, gid1, gid3, gid4, gid9, gid10, gid12, gid13, gid24, gid30, gid38, gid39, gid57, gid59, gid62, gid64, gid68, gid77, gid139, gid140, gid153, gid155, gid156, gid172, gid174 }
p0: { gid5, gid6, gid14, gid33, gid60, gid91, gid112, gid145, gid152, gid157, gid158, gid190, gid191 }
p1: { gid11, gid47, gid73, gid74, gid75, gid76, gid83, gid111, gid149 }
if (s3) then p0
if ((s1 OR s2) AND s3) then p1
)");
}

TEST_F(ClosureGlyphSegmenterTest, FeatureSegments_NoPreGrouping_MidGroup) {
  UnicodeFrequencies freq{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 30},
      {{'b', 'b'}, 29},
  };

  MergeStrategy costs = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq)), 0, 1);
  costs.SetPreClosureProbabilityThreshold(0.55);
  costs.SetPreClosureGroupSize(3);

  SubsetDefinition feat_seg;
  feat_seg.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  feat_seg.codepoints.insert('c');

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'a'},
                                                   {'b'},
                                                   feat_seg,
                                               },
                                               costs);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b'},
      feat_seg,
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);

  // Use heuristic so that segments don't get re-ordered by probability.
  MergeStrategy heuristic = MergeStrategy::Heuristic(0);
  heuristic.SetPreClosureProbabilityThreshold(0.55);
  heuristic.SetPreClosureGroupSize(3);
  segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                          {
                                              {'a'},
                                              feat_seg,
                                              {'b'},
                                          },
                                          heuristic);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // The feature segment comes up mid group so it breaks up the group and
  // segments all stay separate.
  expected_segments = {
      {'a'},
      feat_seg,
      {'b'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest, FeatureSegments_NoPreGrouping_AsFirst) {
  UnicodeFrequencies freq{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 30},
      {{'b', 'b'}, 29},
      {{'c', 'c'}, 28},
  };

  MergeStrategy costs = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq)), 0, 1);
  costs.SetPreClosureProbabilityThreshold(0.55);
  costs.SetPreClosureGroupSize(3);

  SubsetDefinition feat_seg;
  feat_seg.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  feat_seg.codepoints.insert('a');

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   feat_seg,
                                                   {'b'},
                                                   {'c'},
                                               },
                                               costs);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      feat_seg,
      {'b', 'c'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest, PreGrouping_RemappedIndexBug) {
  // Regression test for a bug in assigned updated segment indices after
  // pre-grouping The first segment in a group was always being remapped to
  // segment 0. This uses two separate merge groups to ensure the second one
  // does not end up with segment 0.
  UnicodeFrequencies freq_high{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 100},
  };

  MergeStrategy strategy_0 = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq_high)), 0, 1);

  // Use Heuristic for Group 1 to force merging of whatever ends up in it.
  MergeStrategy strategy_1 = MergeStrategy::Heuristic(1000);
  strategy_1.SetPreClosureProbabilityThreshold(0.5);
  strategy_1.SetPreClosureGroupSize(2);

  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0}, strategy_0},
      {{1, 2}, strategy_1},
  };

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {
                                                   {'a'},
                                                   {'b'},
                                                   {'c'},
                                               },
                                               merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // We should not see 'a' show up in the second group
  std::vector<SubsetDefinition> expected_segments = {
      {'a'},
      {'b', 'c'},
  };
  ASSERT_EQ(segmentation->Segments(), expected_segments);
}

// TODO(garretrieger): test that segments are excluded by init font segment. ie.
// if a segment is present in the init font then it should be cleared out in the
// segmentation.

// TODO(garretrieger): add test where or_set glyphs are moved back to unmapped
// due to found "additional conditions".

TEST_F(ClosureGlyphSegmenterTest,
       AddTableKeyedSegments_FeatureOnlyAndUncovered) {
  ift::config::SegmentationPlan plan;
  btree_map<SegmentSet, MergeStrategy> merge_groups;
  std::vector<SubsetDefinition> segments(4);
  segments[0].codepoints.insert('a');
  segments[1].codepoints.insert('b');
  segments[2].codepoints.insert('c');
  segments[3].feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));

  SegmentSet group;
  group.insert(0);
  group.insert(1);
  group.insert(3);
  merge_groups.insert({group, MergeStrategy::Heuristic(100)});

  SubsetDefinition init_segment;

  auto sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment);
  ASSERT_TRUE(sc.ok()) << sc;

  ASSERT_EQ(plan.non_glyph_segments_size(), 3);

  // Check segment 1 (from merge group)
  {
    uint32_t id = plan.non_glyph_segments(0).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 2);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'a');
    EXPECT_EQ(seg_proto.codepoints().values(1), 'b');
  }

  // Check segment 2 (uncovered)
  {
    uint32_t id = plan.non_glyph_segments(1).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 1);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'c');
  }

  // Check segment 3 (feature only)
  {
    uint32_t id = plan.non_glyph_segments(2).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.features().values_size(), 1);
    EXPECT_EQ(seg_proto.features().values(0), "smcp");
  }
}

TEST_F(ClosureGlyphSegmenterTest, AddTableKeyedSegments_SubtractInitSegment) {
  ift::config::SegmentationPlan plan;
  btree_map<SegmentSet, MergeStrategy> merge_groups;
  std::vector<SubsetDefinition> segments(1);
  segments[0].codepoints.insert('a');
  segments[0].codepoints.insert('b');

  SegmentSet group;
  group.insert(0);
  merge_groups.insert({group, MergeStrategy::Heuristic(100)});

  SubsetDefinition init_segment;
  init_segment.codepoints.insert('a');

  auto sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment);
  ASSERT_TRUE(sc.ok()) << sc;

  ASSERT_EQ(plan.non_glyph_segments_size(), 1);
  uint32_t id = plan.non_glyph_segments(0).values(0);
  const auto& seg_proto = plan.segments().at(id);
  ASSERT_EQ(seg_proto.codepoints().values_size(), 1);
  EXPECT_EQ(seg_proto.codepoints().values(0), 'b');
}

TEST_F(ClosureGlyphSegmenterTest, AddTableKeyedSegments_None) {
  ift::config::SegmentationPlan plan;
  btree_map<SegmentSet, MergeStrategy> merge_groups;
  std::vector<SubsetDefinition> segments = {{'a'}, {'b'}};
  merge_groups.insert({{0, 1}, MergeStrategy::Heuristic(100)});

  SubsetDefinition init_segment;
  auto sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment, ift::config::NONE);
  ASSERT_TRUE(sc.ok()) << sc;
  EXPECT_EQ(plan.non_glyph_segments_size(), 0);
}

TEST_F(ClosureGlyphSegmenterTest, AddTableKeyedSegments_FromFreqData) {
  ift::config::SegmentationPlan plan;

  // Profile 1 covers 'a', 'b', 'f' (where 'f' is not in any input segment and
  // 'a' is in init_segment).
  UnicodeFrequencies freq_1{
      {{'a', 'a'}, 100},
      {{'b', 'b'}, 80},
      {{'f', 'f'}, 50},
  };
  // Profile 2 overlaps with Profile 1 on 'b', and also covers 'c'.
  UnicodeFrequencies freq_2{
      {{'b', 'b'}, 90},
      {{'c', 'c'}, 70},
  };

  MergeStrategy cost_strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq_1)), 0, 1);
  cost_strategy.AddProbabilityProfile(
      *ProbabilityProfile::Unigram(std::move(freq_2)));

  // Input segments:
  // s0: {'a', 'b'}
  // s1: {'c', 'd'} ('c' covered by freq_2, 'd' uncovered)
  // s2: {'e'} (in a heuristic merge group, uncovered by freq data)
  // s3: feature-only {'smcp'}
  SubsetDefinition feat_seg;
  feat_seg.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  std::vector<SubsetDefinition> segments = {
      {'a', 'b'},
      {'c', 'd'},
      {'e'},
      feat_seg,
  };

  // Even if the merge group's segment_ids only lists {0}, FROM_FREQ_DATA bases
  // table keyed segments on the frequency data sets across all input segments.
  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0}, cost_strategy},
      {{2}, MergeStrategy::Heuristic(100)},
  };

  SubsetDefinition init_segment{'a'};

  auto sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment, ift::config::FROM_FREQ_DATA);
  ASSERT_TRUE(sc.ok()) << sc;

  // Expected table keyed segments:
  // 0: freq_1 ({'a', 'b'} - {'a'} = {'b'})
  // 1: freq_2 ({'b', 'c'})
  // 2: uncovered ({'d', 'e'})
  // 3: feature-only ({"smcp"})
  ASSERT_EQ(plan.non_glyph_segments_size(), 4);

  {
    uint32_t id = plan.non_glyph_segments(0).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 1);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'b');
  }
  {
    uint32_t id = plan.non_glyph_segments(1).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 2);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'b');
    EXPECT_EQ(seg_proto.codepoints().values(1), 'c');
  }
  {
    uint32_t id = plan.non_glyph_segments(2).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 2);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'd');
    EXPECT_EQ(seg_proto.codepoints().values(1), 'e');
  }
  {
    uint32_t id = plan.non_glyph_segments(3).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.features().values_size(), 1);
    EXPECT_EQ(seg_proto.features().values(0), "smcp");
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       AddTableKeyedSegments_FromFreqData_DeduplicatesIdenticalSegments) {
  ift::config::SegmentationPlan plan;

  // Multiple probability profiles that intersect the font's codepoints on the
  // exact same subset ({'b', 'c'}), as occurs when several CJK frequency
  // datasets match only shared punctuation in a Latin font.
  UnicodeFrequencies freq_1{
      {{'a', 'a'}, 100},
      {{'b', 'b'}, 80},
      {{'c', 'c'}, 60},
      {{'x', 'x'}, 40},
  };
  UnicodeFrequencies freq_2{
      {{'b', 'b'}, 90},
      {{'c', 'c'}, 70},
      {{'y', 'y'}, 50},
  };
  UnicodeFrequencies freq_3{
      {{'b', 'b'}, 50},
      {{'c', 'c'}, 50},
      {{'z', 'z'}, 50},
  };
  UnicodeFrequencies freq_4{
      {{'d', 'd'}, 100},
  };

  MergeStrategy cjk_like_strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq_1)), 0, 1);
  cjk_like_strategy.AddProbabilityProfile(
      *ProbabilityProfile::Unigram(std::move(freq_2)));
  cjk_like_strategy.AddProbabilityProfile(
      *ProbabilityProfile::Unigram(std::move(freq_3)));

  MergeStrategy other_strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq_4)), 0, 1);

  std::vector<SubsetDefinition> segments = {
      {'a', 'b', 'c'},
      {'d'},
  };
  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0}, cjk_like_strategy},
      {{1}, other_strategy},
  };

  SubsetDefinition init_segment{'a'};

  auto sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment, ift::config::FROM_FREQ_DATA);
  ASSERT_TRUE(sc.ok()) << sc;

  // freq_1, freq_2, and freq_3 all yield {'b', 'c'} after subtracting
  // init_segment and should be deduplicated into a single non-glyph segment.
  ASSERT_EQ(plan.non_glyph_segments_size(), 2);

  {
    uint32_t id = plan.non_glyph_segments(0).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 2);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'b');
    EXPECT_EQ(seg_proto.codepoints().values(1), 'c');
  }
  {
    uint32_t id = plan.non_glyph_segments(1).values(0);
    const auto& seg_proto = plan.segments().at(id);
    ASSERT_EQ(seg_proto.codepoints().values_size(), 1);
    EXPECT_EQ(seg_proto.codepoints().values(0), 'd');
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       AddTableKeyedSegments_FromFreqData_MixedFeatureAndCodepointsFails) {
  ift::config::SegmentationPlan plan;
  UnicodeFrequencies freq{{{'a', 'a'}, 100}};
  MergeStrategy cost_strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(freq)), 0, 1);

  SubsetDefinition mixed_seg;
  mixed_seg.codepoints.insert('a');
  mixed_seg.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  std::vector<SubsetDefinition> segments = {mixed_seg};

  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0}, cost_strategy},
  };

  SubsetDefinition init_segment;
  auto sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment, ift::config::FROM_FREQ_DATA);
  EXPECT_TRUE(absl::IsInvalidArgument(sc)) << sc;

  // Still supported in FROM_MERGE_GROUPS mode.
  sc = ClosureGlyphSegmenter::AddTableKeyedSegments(
      plan, merge_groups, segments, init_segment,
      ift::config::FROM_MERGE_GROUPS);
  EXPECT_TRUE(sc.ok()) << sc;
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_EnforcesMaxPatchSizeOnNonExclusivePatches) {
  // s0 ('i') and s1 ('l') each form ligatures with 'f' in s2:
  //   s0 AND s2 -> {444, 446} (fi, ffi)
  //   s1 AND s2 -> {445, 447} (fl, ffl)
  // s2 also contains enough additional codepoints so that merging with s2
  // directly always exceeds max_patch_size.
  std::vector<SubsetDefinition> segments = {
      {'i'},
      {'l'},
      {'f', 'a', 'b', 'c', 'd', 'e', 'g', 'h', 'j', 'k', 'm', 'n', 'o', 'p'},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  uint32_t merged_exclusive_size = *patch_sizer.GetPatchSize({77, 80});
  uint32_t merged_non_exclusive_size =
      *patch_sizer.GetPatchSize({444, 445, 446, 447});
  ASSERT_LT(merged_exclusive_size, merged_non_exclusive_size);

  // When max_patch_size allows the merged exclusive patch {77, 80} but is
  // smaller than the combined non-exclusive patch {444, 445, 446, 447}, s0 and
  // s1 must not be merged.
  for (ClosureGlyphSegmenter* seg : {&segmenter}) {
    auto not_merged = seg->CodepointToGlyphSegments(
        roboto.get(), {}, segments,
        MergeStrategy::Heuristic(merged_exclusive_size,
                                 merged_non_exclusive_size - 1));
    ASSERT_TRUE(not_merged.ok()) << not_merged.status();
    EXPECT_EQ(not_merged->Segments(), segments);

    // Increasing max_patch_size to accommodate the combined non-exclusive
    // patch allows s0 and s1 to merge.
    auto merged = seg->CodepointToGlyphSegments(
        roboto.get(), {}, segments,
        MergeStrategy::Heuristic(merged_exclusive_size,
                                 merged_non_exclusive_size));
    ASSERT_TRUE(merged.ok()) << merged.status();
    std::vector<SubsetDefinition> expected_merged = {
        {'i', 'l'},
        {},
        segments[2],
    };
    EXPECT_EQ(merged->Segments(), expected_merged);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_CompositeConditionSkipsFinishedSegments) {
  // s0 ('f' plus additional codepoints) already meets min_patch_size, so it is
  // marked finished without merging. s1 ('i') has a composite condition
  // (s0 AND s1) with s0, and s2 ('j') is an active segment after s1.
  // When merging s1, the composite condition (s0 AND s1) must be skipped
  // because s0 is already finished, so s1 merges forward with s2 instead of
  // pulling s0 into s1.
  std::vector<SubsetDefinition> segments = {
      {'f', 'a', 'b', 'c', 'd', 'e', 'g', 'h'},
      {'i'},
      {'j'},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  uint32_t i_j_size = *patch_sizer.GetPatchSize({77, 78});

  for (ClosureGlyphSegmenter* seg : {&segmenter}) {
    auto result = seg->CodepointToGlyphSegments(
        roboto.get(), {}, segments, MergeStrategy::Heuristic(i_j_size));
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        segments[0],
        {'i', 'j'},
        {},
    };
    EXPECT_EQ(result->Segments(), expected);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_CompositeConditionOrdering) {
  // s0 ({Aacute, 'f'}) participates in:
  // - a 3-segment disjunctive condition (s0 OR s1 OR s2) for the acute accent
  //   component shared by Aacute (0xC1), Eacute (0xC9), and Iacute (0xCD), and
  // - a 2-segment conjunctive condition (s0 AND s3) for the 'fi'/'ffi'
  //   ligatures with 'i' in s3.
  // Both merges collapse their respective composite condition into s0's unitary
  // patch, so the smaller 2-segment merge {0, 3} should be prioritized ahead of
  // the 3-segment merge {0, 1, 2}.
  std::vector<SubsetDefinition> segments = {
      {0xC1, 'f'},
      {0xC9},
      {0xCD},
      {'i'},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  // Exclusive glyphs of {0xC1, 'f', 'i'} are gid37 ('A'), gid74 ('f'),
  // gid77 ('i'), gid444 ('fi'), gid446 ('ffi'), gid640 (Aacute).
  uint32_t s0_s3_size = *patch_sizer.GetPatchSize({37, 74, 77, 444, 446, 640});

  for (ClosureGlyphSegmenter* seg : {&segmenter}) {
    auto result = seg->CodepointToGlyphSegments(
        roboto.get(), {}, segments, MergeStrategy::Heuristic(s0_s3_size));
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        {0xC1, 'f', 'i'},
        {0xC9, 0xCD},
        {},
        {},
    };
    EXPECT_EQ(result->Segments(), expected);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_CompositeConditionStripsFeatureSegments) {
  // In Roboto, 's' (s0) and 't' (s2) form a discretionary ligature (gid449)
  // under 'dlig' (s3), giving condition (s0 AND s2 AND s3).
  // When merging codepoint-only segment s0, feature-only segment s3 is stripped
  // from the candidate triggering set, allowing s0 to merge directly with s2
  // via the composite condition rather than falling back to merging with the
  // unrelated adjacent segment s1 ('a').
  SubsetDefinition dlig;
  dlig.feature_tags.insert(HB_TAG('d', 'l', 'i', 'g'));
  std::vector<SubsetDefinition> segments = {
      {'s'},
      {'a'},
      {'t'},
      dlig,
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  uint32_t s_t_size = *patch_sizer.GetPatchSize({87, 88});

  for (ClosureGlyphSegmenter* seg : {&segmenter}) {
    auto result = seg->CodepointToGlyphSegments(
        roboto.get(), {'f', 'F'}, segments,
        MergeStrategy::Heuristic(s_t_size, s_t_size));
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        {'s', 't'},
        {'a'},
        {},
        dlig,
    };
    EXPECT_EQ(result->Segments(), expected);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_BaseSegmentSkipsEmptyExclusiveGlyphs) {
  // s1 and s3 both contain 'c' (gid71), so gid71 has condition (s1 OR s3) and
  // s1 has an empty exclusive glyph set. s3 is outside the merge group {0, 1, 2}
  // so (s1 OR s3) cannot be merged as a composite condition.
  // With no max_patch_size limit, if TryMergingABaseSegment did not skip
  // segments with empty exclusive glyphs, it would merge s1 ('c') into s0 ('a')
  // (leaving s0's exclusive patch size unchanged at 1 glyph) and then also
  // merge s2 ('b'), producing {'a', 'b', 'c'}. Skipping s1 merges only s0 and
  // s2 ('b') to reach min_patch_size.
  std::vector<SubsetDefinition> segments = {
      {'a'},
      {'c'},
      {'b'},
      {'c'},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  uint32_t a_b_size = *patch_sizer.GetPatchSize({69, 70});

  btree_map<SegmentSet, MergeStrategy> merge_groups{
      {{0, 1, 2}, MergeStrategy::Heuristic(a_b_size)},
  };

  for (ClosureGlyphSegmenter* seg : {&segmenter}) {
    auto result =
        seg->CodepointToGlyphSegments(roboto.get(), {}, segments, merge_groups);
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        {'a', 'b'},
        {'c'},
        {},
        {'c'},
    };
    EXPECT_EQ(result->Segments(), expected);
  }
}

TEST_F(ClosureGlyphSegmenterTest, HeuristicStrategy_BatchesInertBaseSegments) {
  // Set up 8 inert segments (s0..s7) where the first 6 segments (s0..s5) are
  // needed to reach min_patch_size, leaving s6 and s7 to merge together.
  std::vector<Segment> segments = {
      {{'a'}}, {{'b'}}, {{'c'}}, {{'d'}}, {{'e'}}, {{'g'}}, {{'h'}}, {{'j'}},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  // Glyphs for 'a', 'b', 'c', 'd', 'e', 'g' are 69, 70, 71, 72, 73, 75.
  uint32_t target_min_size =
      *patch_sizer.GetPatchSize({69, 70, 71, 72, 73, 75});

  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  SegmentSet all_segments{0, 1, 2, 3, 4, 5, 6, 7};
  Merger merger =
      *Merger::New(context, MergeStrategy::Heuristic(target_min_size),
                   all_segments, all_segments);

  // First TryNextMerge() should batch all of {1, 2, 3, 4, 5} into s0 in a
  // single merge operation, stopping at the exact segment (s5) that reaches
  // target_min_size.
  auto modified = merger.TryNextMerge();
  ASSERT_TRUE(modified.ok()) << modified.status();
  ASSERT_TRUE(modified->has_value());
  EXPECT_EQ((*modified)->base_segment, 0);
  EXPECT_EQ((*modified)->segments, (SegmentSet{0, 1, 2, 3, 4, 5}));
  ASSERT_TRUE(context->ReprocessChanged(**modified).ok());

  // Second TryNextMerge() should merge {7} into s6 in a single operation.
  modified = merger.TryNextMerge();
  ASSERT_TRUE(modified.ok()) << modified.status();
  ASSERT_TRUE(modified->has_value());
  EXPECT_EQ((*modified)->base_segment, 6);
  EXPECT_EQ((*modified)->segments, (SegmentSet{6, 7}));
  ASSERT_TRUE(context->ReprocessChanged(**modified).ok());

  // No further merges remain.
  modified = merger.TryNextMerge();
  ASSERT_TRUE(modified.ok()) << modified.status();
  EXPECT_FALSE(modified->has_value());
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_BatchesInertBaseSegmentsSkipsOversized) {
  // s0..s5 are inert segments, where s2 contains many codepoints so that adding
  // s2 to s0 exceeds max_patch_size. Batching into s0 should merge s1, skip
  // oversized s2, and continue batching s3 and s4 to reach min_patch_size.
  std::vector<SubsetDefinition> segments = {
      {'a'},
      {'b'},
      {'k', 'm', 'n', 'o', 'p', 'q', 'r', 'u', 'v', 'w', 'x', 'y', 'z'},
      {'c'},
      {'d'},
      {'e'},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  // Glyphs for 'a', 'b', 'c', 'd' are 69, 70, 71, 72.
  uint32_t a_b_c_d_size = *patch_sizer.GetPatchSize({69, 70, 71, 72});

  for (ClosureGlyphSegmenter* seg : {&segmenter}) {
    auto result = seg->CodepointToGlyphSegments(
        roboto.get(), {}, segments,
        MergeStrategy::Heuristic(a_b_c_d_size, a_b_c_d_size));
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        {'a', 'b', 'c', 'd'},
        {},
        segments[2],
        {},
        {},
        {'e'},
    };
    EXPECT_EQ(result->Segments(), expected);
  }
}

TEST_F(ClosureGlyphSegmenterTest, HeuristicStrategy_MinGroupSize) {
  // 7 inert single-codepoint segments with min_patch_size = 0 and
  // min_group_size = 4. The first 4 segments should batch into s0 in a single
  // merge, leaving the remaining 3 to merge together into s4.
  std::vector<Segment> segments = {
      {{'a'}}, {{'b'}}, {{'c'}}, {{'d'}}, {{'e'}}, {{'g'}}, {{'h'}},
  };

  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  SegmentSet all_segments{0, 1, 2, 3, 4, 5, 6};
  Merger merger = *Merger::New(
      context, MergeStrategy::Heuristic(0, UINT32_MAX, /*min_group_size=*/4),
      all_segments, all_segments);

  auto modified = merger.TryNextMerge();
  ASSERT_TRUE(modified.ok()) << modified.status();
  ASSERT_TRUE(modified->has_value());
  EXPECT_EQ((*modified)->base_segment, 0);
  EXPECT_EQ((*modified)->segments, (SegmentSet{0, 1, 2, 3}));
  ASSERT_TRUE(context->ReprocessChanged(**modified).ok());

  modified = merger.TryNextMerge();
  ASSERT_TRUE(modified.ok()) << modified.status();
  ASSERT_TRUE(modified->has_value());
  EXPECT_EQ((*modified)->base_segment, 4);
  EXPECT_EQ((*modified)->segments, (SegmentSet{4, 5, 6}));
  ASSERT_TRUE(context->ReprocessChanged(**modified).ok());

  modified = merger.TryNextMerge();
  ASSERT_TRUE(modified.ok()) << modified.status();
  EXPECT_FALSE(modified->has_value());
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_MinGroupSize_RespectsBothPatchSizeAndMaxPatchSize) {
  std::vector<SubsetDefinition> segments = {
      {'a'}, {'b'}, {'c'}, {'d'}, {'e'}, {'g'},
  };

  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  // Glyphs for 'a', 'b', 'c', 'd', 'e' are 69, 70, 71, 72, 73.
  uint32_t a_b_size = *patch_sizer.GetPatchSize({69, 70});
  uint32_t a_b_c_size = *patch_sizer.GetPatchSize({69, 70, 71});
  uint32_t a_b_c_d_e_size = *patch_sizer.GetPatchSize({69, 70, 71, 72, 73});

  // 1. min_patch_size met at 2 codepoints, but min_group_size = 4 keeps
  //    merging until 4 codepoints.
  {
    auto result = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, segments,
        MergeStrategy::Heuristic(a_b_size, UINT32_MAX, /*min_group_size=*/4));
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        {'a', 'b', 'c', 'd'}, {}, {}, {}, {'e', 'g'}, {},
    };
    EXPECT_EQ(result->Segments(), expected);
  }

  // 2. min_group_size = 3 met at 3 codepoints, but min_patch_size requires 5
  //    codepoints, so merging continues until both minimums are satisfied.
  {
    auto result = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, segments,
        MergeStrategy::Heuristic(a_b_c_d_e_size, UINT32_MAX,
                                 /*min_group_size=*/3));
    ASSERT_TRUE(result.ok()) << result.status();
    std::vector<SubsetDefinition> expected = {
        {'a', 'b', 'c', 'd', 'e'}, {}, {}, {}, {}, {'g'},
    };
    EXPECT_EQ(result->Segments(), expected);
  }

  // 3. max_patch_size caps merging even when min_group_size is not yet reached.
  {
    auto result = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, segments,
        MergeStrategy::Heuristic(0, a_b_c_size, /*min_group_size=*/5));
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->Segments().at(0), (SubsetDefinition{'a', 'b', 'c'}));
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       HeuristicStrategy_MinGroupSize_NonInertSegments) {
  // 'f' and 'i' interact via the fi ligature (non-inert); 'a', 'b', 'c' are
  // inert. With min_patch_size = 1 and min_group_size = 4, 'f' merges with
  // interacting 'i' first and then continues merging with 'a' and 'b' to reach
  // 4 codepoints.
  std::vector<SubsetDefinition> segments = {{'f'}, {'a'}, {'b'}, {'i'}, {'c'}};
  auto result = segmenter.CodepointToGlyphSegments(
      roboto.get(), {}, segments,
      MergeStrategy::Heuristic(1, UINT32_MAX, /*min_group_size=*/4));
  ASSERT_TRUE(result.ok()) << result.status();
  std::vector<SubsetDefinition> expected = {
      {'f', 'i', 'a', 'b'}, {}, {}, {}, {'c'},
  };
  EXPECT_EQ(result->Segments(), expected);
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

TEST_F(ClosureGlyphSegmenterTest,
       Validation_RejectsDeprecatedConditionAnalysisModes) {
  for (auto target_mode : {ift::config::IFT, ift::config::UNICODE_RANGE}) {
    for (auto mode :
         {ift::config::CLOSURE_ONLY, ift::config::CLOSURE_AND_DEP_GRAPH,
          ift::config::CLOSURE_AND_VALIDATE_DEP_GRAPH}) {
      ClosureGlyphSegmenter seg(8, 8, mode, resolver, target_mode);
      auto result =
          seg.CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}});
      EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
    }
  }
}

#pragma GCC diagnostic pop

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRangeValidation_RejectsFeatureSegments) {
  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE);
  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));
  auto result =
      seg.CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, smcp});
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRangeValidation_RejectsInitFontMerging) {
  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE);
  MergeStrategy strategy = MergeStrategy::CostBased(ProbabilityProfile(
      std::make_shared<MockProbabilityCalculator>(
          std::vector<std::pair<Segment, double>>{}),
      -50.0));
  auto result = seg.CodepointToGlyphSegments(roboto.get(), {'a'},
                                             {{'b'}, {'c'}}, strategy);
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
}

TEST_F(ClosureGlyphSegmenterTest, UnicodeRangeValidation_RejectsPatchMerging) {
  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE);
  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(std::make_shared<MockProbabilityCalculator>(
          std::vector<std::pair<Segment, double>>{})));
  strategy.SetUsePatchMerges(true);
  auto result = seg.CodepointToGlyphSegments(roboto.get(), {'a'},
                                             {{'b'}, {'c'}}, strategy);
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRangeValidation_RejectsInvalidThreshold) {
  ClosureGlyphSegmenter seg_neg(8, 8, DEP_GRAPH_ONLY, resolver,
                                ift::config::UNICODE_RANGE, -0.1);
  auto result =
      seg_neg.CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}});
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();

  ClosureGlyphSegmenter seg_gt1(8, 8, DEP_GRAPH_ONLY, resolver,
                                ift::config::UNICODE_RANGE, 1.1);
  result =
      seg_gt1.CodepointToGlyphSegments(roboto.get(), {'a'}, {{'b'}, {'c'}});
  EXPECT_TRUE(absl::IsInvalidArgument(result.status())) << result.status();
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_MakeActivationConditionsDisjoint_AndAndOrConditions) {
  std::vector<SubsetDefinition> segments = {
      {'b'}, {'f'}, {'i'}, {'c', 'd'}, {'d', 'e'}};

  for (auto analysis_mode :
       {DEP_GRAPH_ONLY, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION}) {
    ClosureGlyphSegmenter seg(8, 8, analysis_mode, resolver,
                              ift::config::UNICODE_RANGE);
    auto segmentation =
        seg.CodepointToGlyphSegments(roboto.get(), {'a'}, segments);
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    // 'f' (s1) and 'i' (s2) merge due to conjunctive ligature condition.
    // {'c', 'd'} (s3) and {'d', 'e'} (s4) merge due to disjunctive condition.
    std::vector<SubsetDefinition> expected_segments = {
        {'b'}, {'f', 'i'}, {}, {'c', 'd', 'e'}, {}};
    EXPECT_EQ(segmentation->Segments(), expected_segments);

    for (const auto& cond : segmentation->Conditions()) {
      EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
    }

    EXPECT_EQ(segmentation->ToString(),
              R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid74, gid77, gid444, gid446 }
p2: { gid71, gid72, gid73 }
if (s0) then p0
if (s1) then p1
if (s3) then p2
)");
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_MakeActivationConditionsDisjoint_ComplexConditions) {
  for (auto analysis_mode :
       {DEP_GRAPH_ONLY, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION}) {
    ClosureGlyphSegmenter seg(8, 8, analysis_mode, resolver,
                              ift::config::UNICODE_RANGE);
    auto segmentation = seg.CodepointToGlyphSegments(
        noto_nastaliq_urdu.get(), {},
        {{0x20}, {0x62a}, {0x62b}, {0x62c}, {0x62d}});
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    std::vector<SubsetDefinition> expected_segments = {
        {0x20, 0x62a, 0x62b, 0x62c, 0x62d}, {}, {}, {}, {}};
    EXPECT_EQ(segmentation->Segments(), expected_segments);
    EXPECT_EQ(segmentation->Conditions().size(), 1);

    for (const auto& cond : segmentation->Conditions()) {
      EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
    }

    EXPECT_EQ(segmentation->Conditions().size(), 1);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_MakeActivationConditionsDisjoint_ProbabilityThreshold) {
  // Configure probabilities:
  // 'f' (0.8) and 'i' (0.7) -> P(f AND i) = 0.56 >= 0.2 (merged)
  // 0xc1 (0.05) and 0x106 (0.01) -> P(0xc1 OR 0x106) = 0.0595 < 0.2 (skipped)
  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'f'}), 0.8},
          {Segment({'i'}), 0.7},
          {Segment({'f', 'i'}), 0.94},
          {Segment({0xc1}), 0.05},
          {Segment({0x106}), 0.01},
          {Segment({0xc1, 0x106}), 0.0595},
      });
  MergeStrategy strategy =
      MergeStrategy::CostBased(ProbabilityProfile(calc),
                               /*network_overhead_cost=*/0,
                               /*min_group_size=*/1);
  strategy.SetOptimizationCutoffFraction(1.0);
  strategy.SetUsePatchMerges(false);

  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE,
                            /*disjoint_conditions_probability_threshold=*/0.2);

  auto segmentation = seg.CodepointToGlyphSegments(
      roboto.get(), {'a'}, {{'f'}, {'i'}, {0xc1}, {0x106}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // 'f' and 'i' were merged into s0; 0xc1 (s1) and 0x106 (s2) were not merged,
  // and non-exclusive patches ({gid117, gid169, gid667} and {gid141, gid609,
  // gid679}) below the probability threshold were omitted.
  std::vector<SubsetDefinition> expected_segments = {
      {'f', 'i'}, {0xc1}, {0x106}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);

  for (const auto& cond : segmentation->Conditions()) {
    EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
  }

  EXPECT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69 }
p0: { gid74, gid77, gid444, gid446 }
p1: { gid37, gid640 }
p2: { gid39, gid700 }
if (s0) then p0
if (s1) then p1
if (s2) then p2
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_MakeActivationConditionsDisjoint_SimplifiedConditions) {
  for (auto analysis_mode :
       {DEP_GRAPH_ONLY,
        DEP_GRAPH_ONLY_WITH_SIMPLIFICATION}) {
    ClosureGlyphSegmenter seg(8, 8, analysis_mode, resolver,
                              ift::config::UNICODE_RANGE);

    // Case 1 (Or absorption):
    // 0xFB01 (fi) and 0xFB03 (ffi) share segment s1 with 'f'. Ligature
    // formation simplifies s1 OR (s1 AND s2) -> s1, masking the interaction with
    // 'i' (s2).
    auto segmentation = seg.CodepointToGlyphSegments(
        roboto.get(), {'a'}, {{'b'}, {'f', 0xFB01, 0xFB03}, {'i'}});
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    std::vector<SubsetDefinition> expected_or_segments = {
        {'b'}, {'f', 'i', 0xFB01, 0xFB03}, {}};
    EXPECT_EQ(segmentation->Segments(), expected_or_segments);

    for (const auto& cond : segmentation->Conditions()) {
      EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
    }

    EXPECT_EQ(segmentation->ToString(),
              R"(initial font: { gid0, gid69 }
p0: { gid70 }
p1: { gid74, gid77, gid444, gid446 }
if (s0) then p0
if (s1) then p1
)");

    // Case 2 (And absorption):
    // In Roboto's ccmp lookup, 'i' followed by {0x0300, 0x0485} triggers
    // dotlessi. With {'i', 0x0300} in s1 and {0x0485} in s2, dotlessi's
    // condition simplifies via s1 AND (s1 OR s2) -> s1, masking s2.
    segmentation = seg.CodepointToGlyphSegments(
        roboto.get(), {'b'}, {{'c'}, {'i', 0x0300}, {0x0485}});
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    std::vector<SubsetDefinition> expected_and_segments = {
        {'c'}, {'i', 0x0300, 0x0485}, {}};
    EXPECT_EQ(segmentation->Segments(), expected_and_segments);

    for (const auto& cond : segmentation->Conditions()) {
      EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
    }
    EXPECT_EQ(segmentation->Conditions().size(), 2);
  }
}

TEST_F(
    ClosureGlyphSegmenterTest,
    UnicodeRange_MakeActivationConditionsDisjoint_SimplifiedConditions_ProbabilityThreshold) {
  // Configure probabilities:
  // {'f', 0xFB02, 0xFB04} (0.8) and {'l'} (0.7) -> P(s0 AND s1) = 0.56 >= 0.2
  // (should merge despite Or absorption simplifying s0 OR (s0 AND s1) -> s0).
  // {'j', 0x0300} (0.05) and {0x0485} (0.01) -> P <= 0.0595 < 0.2 (below
  // threshold; skipped).
  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'f', 0xFB02, 0xFB04}), 0.8},
          {Segment({'l'}), 0.7},
          {Segment({'f', 'l', 0xFB02, 0xFB04}), 0.94},
          {Segment({'j', 0x0300}), 0.05},
          {Segment({0x0485}), 0.01},
          {Segment({'j', 0x0300, 0x0485}), 0.0595},
      });
  MergeStrategy strategy =
      MergeStrategy::CostBased(ProbabilityProfile(calc),
                               /*network_overhead_cost=*/0,
                               /*min_group_size=*/1);
  strategy.SetOptimizationCutoffFraction(1.0);
  strategy.SetUsePatchMerges(false);

  ClosureGlyphSegmenter seg(8, 8,
                            DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE,
                            /*disjoint_conditions_probability_threshold=*/0.2);

  auto segmentation = seg.CodepointToGlyphSegments(
      roboto.get(), {'b'},
      {{'f', 0xFB02, 0xFB04}, {'l'}, {'j', 0x0300}, {0x0485}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'f', 'l', 0xFB02, 0xFB04}, {'j', 0x0300}, {0x0485}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);

  for (const auto& cond : segmentation->Conditions()) {
    EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_InitialGlyphProbabilitiesCached) {
  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'f'}), 0.8},
          {Segment({'i'}), 0.7},
          {Segment({'f', 'i'}), 0.94},
          {Segment({0xc1}), 0.05},
          {Segment({0x106}), 0.01},
          {Segment({0xc1, 0x106}), 0.0595},
      });

  std::vector<Segment> segments = {
      Segment({'f'}), Segment({'i'}), Segment({0xc1}), Segment({0x106})};

  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, DEP_GRAPH_ONLY, 8, 8, resolver,
      ift::config::UNICODE_RANGE);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  ASSERT_TRUE(context->CacheInitialGlyphProbabilities({calc}).ok());
  const auto& initial_probs = context->InitialGlyphProbabilities();

  // Glyph 74 is 'f' (P = 0.8), glyph 77 is 'i' (P = 0.7).
  // Glyph 444 is 'fi' ligature which has condition (s0 AND s1) -> P = 0.56.
  EXPECT_NEAR(initial_probs.at(74), 0.8, 1e-6);
  EXPECT_NEAR(initial_probs.at(77), 0.7, 1e-6);
  EXPECT_NEAR(initial_probs.at(444), 0.56, 1e-6);

  // Glyphs 117, 169, 667 are acute accent components with condition (s2 OR s3)
  // -> P = 0.0595.
  EXPECT_NEAR(initial_probs.at(117), 0.0595, 1e-6);
  EXPECT_NEAR(initial_probs.at(169), 0.0595, 1e-6);
  EXPECT_NEAR(initial_probs.at(667), 0.0595, 1e-6);

  // Glyphs 37 ('Á' / 0xc1) and 39 ('Ć' / 0x106)
  EXPECT_NEAR(initial_probs.at(37), 0.05, 1e-6);
  EXPECT_NEAR(initial_probs.at(39), 0.01, 1e-6);
}

TEST_F(ClosureGlyphSegmenterTest,
       SegmentationContext_InteractingSegmentsAndGlyphs) {
  // 1. Basic case with no masked interactions
  {
    std::vector<Segment> segments = {
        Segment({'b'}),      Segment({'f'}), Segment({'i'}),
        Segment({'c', 'd'}), Segment({'d', 'e'}),
    };
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {'a'}, segments, DEP_GRAPH_ONLY, 8, 8, resolver,
        ift::config::UNICODE_RANGE);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = std::move(*context_or);

    btree_map<std::pair<ActivationCondition, SegmentSet>, ift::common::GlyphSet>
        expected = {
            {{ActivationCondition::and_segments({1, 2}, 0), SegmentSet{1, 2}},
             ift::common::GlyphSet{444, 446}},
            {{ActivationCondition::or_segments({3, 4}, 0), SegmentSet{3, 4}},
             ift::common::GlyphSet{72}},
        };
    EXPECT_EQ(context->InteractingSegmentsAndGlyphs(), expected);
  }

  // 2. case with masked interactions.
  {
    std::vector<Segment> segments = {
        Segment({'b'}),
        Segment({'f', 0xFB01, 0xFB03}),
        Segment({'i'}),
    };
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {'a'}, segments, DEP_GRAPH_ONLY, 8, 8, resolver,
        ift::config::UNICODE_RANGE);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = std::move(*context_or);

    btree_map<std::pair<ActivationCondition, SegmentSet>, ift::common::GlyphSet>
        expected = {
            {{ActivationCondition::exclusive_segment(1, 0), SegmentSet{1, 2}},
             ift::common::GlyphSet{444, 446}},
        };
    EXPECT_EQ(context->InteractingSegmentsAndGlyphs(), expected);
  }

  // 3. Distinct interacting segment sets sharing the same simplified
  // ActivationCondition remain separate entries rather than being unioned.
  {
    std::vector<Segment> segments = {
        Segment({'b'}),
        Segment({'f', 0xFB01, 0xFB02, 0xFB03, 0xFB04}),
        Segment({'i'}),
        Segment({'l'}),
    };
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {'a'}, segments, DEP_GRAPH_ONLY, 8, 8, resolver,
        ift::config::UNICODE_RANGE);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = std::move(*context_or);

    btree_map<std::pair<ActivationCondition, SegmentSet>, ift::common::GlyphSet>
        expected = {
            {{ActivationCondition::exclusive_segment(1, 0), SegmentSet{1, 2}},
             ift::common::GlyphSet{444, 446}},
            {{ActivationCondition::exclusive_segment(1, 0), SegmentSet{1, 3}},
             ift::common::GlyphSet{445, 447}},
        };
    EXPECT_EQ(context->InteractingSegmentsAndGlyphs(), expected);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_InitialSegmentCodepointsAndFeatures) {
  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE);
  SubsetDefinition init;
  init.codepoints = {'f'};
  init.gids = {70};  // 'b'
  init.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));

  // Since 'f' is in initial_segment (included in all subsets), 'i' can stay in
  // its own segment and its exclusive patch includes the fi ligatures + smcp
  // variants without needing 'i' to merge with another segment.
  auto segmentation =
      seg.CodepointToGlyphSegments(roboto.get(), init, {{'i'}, {'c'}});
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {{'i'}, {'c'}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);
  EXPECT_TRUE(segmentation->InitialFontSegment().codepoints.contains('f'));
  EXPECT_TRUE(segmentation->InitialFontSegment().gids.contains(70));
  EXPECT_TRUE(segmentation->InitialFontSegment().feature_tags.contains(
      HB_TAG('s', 'm', 'c', 'p')));

  auto plan = segmentation->ToSegmentationPlanProto();
  EXPECT_EQ(plan.glyph_patch_conditions_size(), 2);
  EXPECT_GT(plan.initial_codepoints().values_size(), 0);
  EXPECT_GT(plan.initial_glyphs().values_size(), 0);
  EXPECT_EQ(plan.initial_features().values_size(), 1);
  EXPECT_EQ(plan.initial_features().values(0), "smcp");
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_MakeActivationConditionsDisjoint_SpansMultipleMergeGroups) {
  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE);

  // s0 ('f') and s1 ('i') are non-shared in Group 0 and interact via 'fi'.
  // s2 ('l') and s3 (0xC1) are non-shared in Group 1; 'l' interacts with 'f'
  // across Group 0 and Group 1 via 'fl'.
  // s4 (0x106) is shared between Group 0 and Group 1 and interacts with 0xC1
  // via the acute accent component.
  // MakeActivationConditionsDisjoint only merges within the non-shared segments
  // of each group, so 'f' and 'i' merge into {'f', 'i'}, while cross-group
  // ('f' + 'l') and shared-segment (0xC1 + 0x106) interactions are not merged.
  std::vector<SubsetDefinition> segments = {
      {'f'}, {'i'}, {'l'}, {0xC1}, {0x106}};

  auto calc_0 = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'f'}), 0.5},
          {Segment({'i'}), 0.4},
          {Segment({'f', 'i'}), 0.7},
          {Segment({0x106}), 0.1},
      });
  auto calc_1 = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'l'}), 0.4},
          {Segment({0xC1}), 0.3},
          {Segment({'l', 0xC1}), 1.0},
          {Segment({0x106}), 0.1},
      });

  MergeStrategy strategy_0 = MergeStrategy::CostBased(
      ProbabilityProfile(calc_0), /*network_overhead_cost=*/0,
      /*min_group_size=*/1);
  strategy_0.SetUsePatchMerges(false);

  MergeStrategy strategy_1 = MergeStrategy::CostBased(
      ProbabilityProfile(calc_1), /*network_overhead_cost=*/0,
      /*min_group_size=*/1);
  strategy_1.SetUsePatchMerges(false);

  btree_map<SegmentSet, MergeStrategy> merge_groups = {
      {{0, 1, 4}, strategy_0},
      {{2, 3, 4}, strategy_1},
  };

  auto segmentation =
      seg.CodepointToGlyphSegments(roboto.get(), {'a'}, segments, merge_groups);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'f', 'i'}, {'l'}, {0xC1}, {0x106}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_MakeActivationConditionsDisjoint_ReordersByNewProbability) {
  ClosureGlyphSegmenter seg(8, 8, DEP_GRAPH_ONLY, resolver,
                            ift::config::UNICODE_RANGE);

  // Initially {'b'} (0.5) > {'f'} (0.4) > {'i'} (0.3) > {'c'} (0.1).
  // After MakeActivationConditionsDisjoint merges {'f'} and {'i'} into
  // {'f', 'i'} (0.65), {'f', 'i'} has the highest probability and is reordered
  // to s0 ahead of {'b'} (s1) and {'c'} (s2).
  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'b'}), 0.5},
          {Segment({'f'}), 0.4},
          {Segment({'i'}), 0.3},
          {Segment({'c'}), 0.1},
          {Segment({'f', 'i'}), 0.65},
          {Segment({'b', 'f', 'i'}), 1.0},
          {Segment({'c', 'f', 'i'}), 1.0},
          {Segment({'b', 'c'}), 1.0},
      });

  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(calc), /*network_overhead_cost=*/0,
      /*min_group_size=*/1);
  strategy.SetUsePatchMerges(false);

  auto segmentation = seg.CodepointToGlyphSegments(
      roboto.get(), {'a'}, {{'b'}, {'f'}, {'i'}, {'c'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'f', 'i'}, {'b'}, {'c'}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest, UnicodeRange_Woff2PatchSizeCostFunction) {
  // 'b' and 'c' do not interact in Roboto. With P('b') = 0.6, P('c') = 0.6,
  // P({'b', 'c'}) = 0.84, and network_overhead_cost = 0:
  // - In IFT mode, glyph-keyed patches only have a small patch header, so
  //   0.6 * size('b') + 0.6 * size('c') < 0.84 * size({'b', 'c'}) and the
  //   segments remain separate.
  // - In UNICODE_RANGE mode, each patch is a standalone WOFF2 font subset that
  //   includes shared font table overhead (~1.4KB), so merging deduplicates the
  //   shared table overhead and reduces total expected bytes for both
  //   brotli_quality > 0 (Woff2PatchSizeCache) and brotli_quality == 0
  //   (EstimatedWoff2PatchSizeCache).
  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'b'}), 0.6},
          {Segment({'c'}), 0.6},
          {Segment({'b', 'c'}), 0.84},
      });
  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(calc), /*network_overhead_cost=*/0,
      /*min_group_size=*/1);
  strategy.SetUsePatchMerges(false);

  {
    ClosureGlyphSegmenter ift_seg(1, 1, DEP_GRAPH_ONLY, resolver,
                                  ift::config::IFT);
    auto ift_segmentation = ift_seg.CodepointToGlyphSegments(
        roboto.get(), {'a'}, {{'b'}, {'c'}}, strategy);
    ASSERT_TRUE(ift_segmentation.ok()) << ift_segmentation.status();
    std::vector<SubsetDefinition> expected_ift = {{'b'}, {'c'}};
    EXPECT_EQ(ift_segmentation->Segments(), expected_ift);
  }

  for (uint32_t quality : {0u, 1u}) {
    ClosureGlyphSegmenter ur_seg(quality, quality, DEP_GRAPH_ONLY, resolver,
                                 ift::config::UNICODE_RANGE);
    auto ur_segmentation = ur_seg.CodepointToGlyphSegments(
        roboto.get(), {'a'}, {{'b'}, {'c'}}, strategy);
    ASSERT_TRUE(ur_segmentation.ok()) << ur_segmentation.status();
    std::vector<SubsetDefinition> expected_ur = {{'b', 'c'}, {}};
    EXPECT_EQ(ur_segmentation->Segments(), expected_ur)
        << "quality=" << quality;
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_PostCutoffMergesInCodepointOrder) {
  // 'y' and 'z' are high-probability above-cutoff segments that merge with
  // each other to satisfy min_group_size = 2. The four low-probability
  // post-cutoff segments have scrambled probability order: 'd' > 'a' > 'c' >
  // 'b'.
  // - In IFT mode, post-cutoff merging follows probability order:
  //   {'d', 'a'} and {'c', 'b'}.
  // - In UNICODE_RANGE mode, post-cutoff merging follows codepoint order:
  //   {'a', 'b'} and {'c', 'd'}.
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 10000},
      {{'y', 'y'}, 9500},
      {{'z', 'z'}, 9500},
      {{'d', 'd'}, 4},
      {{'a', 'a'}, 3},
      {{'c', 'c'}, 2},
      {{'b', 'b'}, 1},
  };
  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75,
      /*min_group_size=*/2);
  strategy.SetOptimizationCutoffFraction(0.05);
  strategy.SetUsePatchMerges(false);

  std::vector<SubsetDefinition> inputs = {
      {'y'}, {'z'}, {'d'}, {'a'}, {'c'}, {'b'},
  };

  auto non_empty_segments = [](const GlyphSegmentation& seg) {
    absl::btree_set<CodepointSet> out;
    for (const auto& s : seg.Segments()) {
      if (!s.Empty()) {
        out.insert(s.codepoints);
      }
    }
    return out;
  };

  {
    ClosureGlyphSegmenter ift_seg(0, 0, DEP_GRAPH_ONLY, resolver,
                                  ift::config::IFT);
    auto ift_result =
        ift_seg.CodepointToGlyphSegments(roboto.get(), {}, inputs, strategy);
    ASSERT_TRUE(ift_result.ok()) << ift_result.status();
    EXPECT_EQ(non_empty_segments(*ift_result),
              (absl::btree_set<CodepointSet>{
                  {'y', 'z'}, {'a', 'd'}, {'b', 'c'}}));
  }

  {
    ClosureGlyphSegmenter ur_seg(0, 0, DEP_GRAPH_ONLY, resolver,
                                 ift::config::UNICODE_RANGE);
    auto ur_result =
        ur_seg.CodepointToGlyphSegments(roboto.get(), {}, inputs, strategy);
    ASSERT_TRUE(ur_result.ok()) << ur_result.status();
    EXPECT_EQ(non_empty_segments(*ur_result),
              (absl::btree_set<CodepointSet>{
                  {'y', 'z'}, {'a', 'b'}, {'c', 'd'}}));
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_AboveCutoffFallsThroughToPostCutoffInCodepointOrder) {
  auto non_empty_segments = [](const GlyphSegmentation& seg) {
    absl::btree_set<CodepointSet> out;
    for (const auto& s : seg.Segments()) {
      if (!s.Empty()) {
        out.insert(s.codepoints);
      }
    }
    return out;
  };

  ClosureGlyphSegmenter ur_seg(0, 0, DEP_GRAPH_ONLY, resolver,
                               ift::config::UNICODE_RANGE);

  // Above-cutoff 'c' has no other above-cutoff partner, so it falls through to
  // post-cutoff segments {'a', 'd', 'e'} and picks 'd' (first >= 'c').
  {
    UnicodeFrequencies frequencies{
        {{' ', ' '}, 10000},
        {{'c', 'c'}, 9500},
        {{'a', 'a'}, 3},
        {{'e', 'e'}, 2},
        {{'d', 'd'}, 1},
    };
    MergeStrategy strategy = MergeStrategy::CostBased(
        *ProbabilityProfile::Unigram(std::move(frequencies)), 75,
        /*min_group_size=*/2);
    strategy.SetOptimizationCutoffFraction(0.05);
    strategy.SetUsePatchMerges(false);

    auto result = ur_seg.CodepointToGlyphSegments(
        roboto.get(), {}, {{'c'}, {'a'}, {'e'}, {'d'}}, strategy);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(non_empty_segments(*result),
              (absl::btree_set<CodepointSet>{{'c', 'd'}, {'a', 'e'}}));
  }

  // Above-cutoff 'z' is larger than all post-cutoff segments {'a', 'b', 'd'},
  // so codepoint lookup wraps around to 'a'.
  {
    UnicodeFrequencies frequencies{
        {{' ', ' '}, 10000},
        {{'z', 'z'}, 9500},
        {{'d', 'd'}, 3},
        {{'b', 'b'}, 2},
        {{'a', 'a'}, 1},
    };
    MergeStrategy strategy = MergeStrategy::CostBased(
        *ProbabilityProfile::Unigram(std::move(frequencies)), 75,
        /*min_group_size=*/2);
    strategy.SetOptimizationCutoffFraction(0.05);
    strategy.SetUsePatchMerges(false);

    auto result = ur_seg.CodepointToGlyphSegments(
        roboto.get(), {}, {{'z'}, {'d'}, {'b'}, {'a'}}, strategy);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(non_empty_segments(*result),
              (absl::btree_set<CodepointSet>{{'a', 'z'}, {'b', 'd'}}));
  }
}

TEST_F(ClosureGlyphSegmenterTest, UnicodeRange_HeuristicMergesInCodepointOrder) {
  auto non_empty_segments = [](const GlyphSegmentation& seg) {
    absl::btree_set<CodepointSet> out;
    for (const auto& s : seg.Segments()) {
      if (!s.Empty()) {
        out.insert(s.codepoints);
      }
    }
    return out;
  };

  // Inert segments in scrambled input order. With min_group_size = 3:
  // - In IFT mode, heuristic merging follows segment index order:
  //   {'g', 'b', 'e'} and {'a', 'd', 'c'}.
  // - In UNICODE_RANGE mode, heuristic merging follows codepoint order:
  //   {'a', 'b', 'c'} and {'d', 'e', 'g'}.
  std::vector<SubsetDefinition> inputs = {
      {'g'}, {'b'}, {'e'}, {'a'}, {'d'}, {'c'},
  };
  MergeStrategy strategy =
      MergeStrategy::Heuristic(0, UINT32_MAX, /*min_group_size=*/3);

  {
    ClosureGlyphSegmenter ift_seg(0, 0, DEP_GRAPH_ONLY, resolver,
                                  ift::config::IFT);
    auto ift_result =
        ift_seg.CodepointToGlyphSegments(roboto.get(), {}, inputs, strategy);
    ASSERT_TRUE(ift_result.ok()) << ift_result.status();
    EXPECT_EQ(non_empty_segments(*ift_result),
              (absl::btree_set<CodepointSet>{{'b', 'e', 'g'},
                                             {'a', 'c', 'd'}}));
  }

  {
    ClosureGlyphSegmenter ur_seg(0, 0, DEP_GRAPH_ONLY, resolver,
                                 ift::config::UNICODE_RANGE);
    auto ur_result =
        ur_seg.CodepointToGlyphSegments(roboto.get(), {}, inputs, strategy);
    ASSERT_TRUE(ur_result.ok()) << ur_result.status();
    EXPECT_EQ(non_empty_segments(*ur_result),
              (absl::btree_set<CodepointSet>{{'a', 'b', 'c'},
                                             {'d', 'e', 'g'}}));
  }

  // Verify inert batching merges each codepoint-contiguous batch in a single
  // TryNextMerge step.
  {
    std::vector<Segment> segments = {
        {{'g'}}, {{'b'}}, {{'e'}}, {{'a'}}, {{'d'}}, {{'c'}},
    };
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, segments, DEP_GRAPH_ONLY, 0, 0, resolver,
        ift::config::UNICODE_RANGE);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = std::move(*context_or);

    SegmentSet all_segments{0, 1, 2, 3, 4, 5};
    Merger merger = *Merger::New(context, strategy, all_segments, all_segments);

    auto modified = merger.TryNextMerge();
    ASSERT_TRUE(modified.ok()) << modified.status();
    ASSERT_TRUE(modified->has_value());
    EXPECT_EQ((*modified)->base_segment, 3);  // 'a'
    EXPECT_EQ((*modified)->segments, (SegmentSet{1, 3, 5}));  // 'b', 'a', 'c'
    ASSERT_TRUE(context->ReprocessChanged(**modified).ok());

    modified = merger.TryNextMerge();
    ASSERT_TRUE(modified.ok()) << modified.status();
    ASSERT_TRUE(modified->has_value());
    EXPECT_EQ((*modified)->base_segment, 4);  // 'd'
    EXPECT_EQ((*modified)->segments, (SegmentSet{0, 2, 4}));  // 'g', 'e', 'd'
    ASSERT_TRUE(context->ReprocessChanged(**modified).ok());

    modified = merger.TryNextMerge();
    ASSERT_TRUE(modified.ok()) << modified.status();
    EXPECT_FALSE(modified->has_value());
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       UnicodeRange_HeuristicNonInertMergesInCodepointOrder) {
  // 'f' and 'i' interact via the fi ligature (non-inert), while 'e', 'g', 'h',
  // and 'j' are inert. Using Merger directly keeps 'f' and 'i' non-inert
  // (as can happen across merge group boundaries), exercising both inert and
  // non-inert candidate selection in codepoint order:
  // {'e', 'f', 'g'} and {'h', 'i', 'j'}.
  std::vector<Segment> segments = {
      {{'i'}}, {{'g'}}, {{'f'}}, {{'e'}}, {{'h'}}, {{'j'}},
  };
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, DEP_GRAPH_ONLY, 0, 0, resolver,
      ift::config::UNICODE_RANGE);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  MergeStrategy strategy =
      MergeStrategy::Heuristic(1, UINT32_MAX, /*min_group_size=*/3);
  SegmentSet all_segments{0, 1, 2, 3, 4, 5};
  Merger merger = *Merger::New(context, strategy, all_segments, all_segments);

  while (true) {
    auto modified = merger.TryNextMerge();
    ASSERT_TRUE(modified.ok()) << modified.status();
    if (!modified->has_value()) {
      break;
    }
    ASSERT_TRUE(context->ReprocessChanged(**modified).ok());
  }

  absl::btree_set<CodepointSet> non_empty;
  for (const auto& s : context->SegmentationInfo().Segments()) {
    if (!s.Definition().Empty()) {
      non_empty.insert(s.Definition().codepoints);
    }
  }
  EXPECT_EQ(non_empty,
            (absl::btree_set<CodepointSet>{{'e', 'f', 'g'}, {'h', 'i', 'j'}}));
}

TEST_F(ClosureGlyphSegmenterTest, UnicodeRange_TotalCosts) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 95}, {{'b', 'b'}, 50}, {{'c', 'c'}, 25},
  };
  auto calculator =
      std::make_shared<UnigramProbabilityCalculator>(std::move(frequencies));

  GlyphSegmentation segmentation({'a'}, {});
  auto sc = GlyphSegmentation::ConditionsToSegmentation(
      {
          {ActivationCondition::exclusive_segment(0, 0), {70}},
          {ActivationCondition::exclusive_segment(1, 0), {71}},
      },
      segmentation);
  ASSERT_TRUE(sc.ok()) << sc;
  segmentation.CopySegments({{'b'}, {'c'}});

  ClosureGlyphSegmenter ift_seg(8, 8, DEP_GRAPH_ONLY, resolver,
                                ift::config::IFT);
  std::vector<SegmentationCost> ift_costs =
      *ift_seg.TotalCosts(roboto.get(), segmentation, {calculator});

  ClosureGlyphSegmenter ur_seg(8, 8, DEP_GRAPH_ONLY, resolver,
                               ift::config::UNICODE_RANGE);
  std::vector<SegmentationCost> ur_costs =
      *ur_seg.TotalCosts(roboto.get(), segmentation, {calculator});

  EXPECT_EQ(ur_costs[0].ift_init_cost, 0.0);
  EXPECT_EQ(ur_costs[0].ideal_init_cost, 0.0);
  EXPECT_GT(ur_costs[0].ift_patch_cost, ift_costs[0].ift_patch_cost);

  SubsetDefinition base_subset = segmentation.InitialFontSegment();
  base_subset.gids.union_set(segmentation.InitialFontGlyphClosure());
  Woff2PatchSizeCache woff2_sizer(roboto.get(), base_subset, 11);
  double size_0 = (double)*woff2_sizer.GetPatchSize({70});
  double size_1 = (double)*woff2_sizer.GetPatchSize({71});
  double p_b = calculator->ComputeProbability('b').Value();
  double p_c = calculator->ComputeProbability('c').Value();
  double expected_patch_cost = p_b * (size_0 + kDefaultNetworkCost) +
                               p_c * (size_1 + kDefaultNetworkCost);
  EXPECT_NEAR(ur_costs[0].ift_patch_cost, expected_patch_cost, 1e-6);
}

TEST_F(ClosureGlyphSegmenterTest, AllPairsMerging_AvoidsGreedyTrap_EndToEnd) {
  PatchSizeCacheImpl patch_sizer(roboto.get(), segmenter.brotli_quality());
  double size_a = *patch_sizer.GetPatchSize({69}) + 75.0;
  double size_b = *patch_sizer.GetPatchSize({70}) + 75.0;
  double size_ab = *patch_sizer.GetPatchSize({69, 70}) + 75.0;

  double p_a = 0.50;
  double p_b = 0.45;
  double p_c = 0.44;
  // Choose P({'a', 'b'}) so that merging {'a'} and {'b'} has a small negative
  // cost delta (-5.0 bytes), while {'b'} and {'c'} co-occur (P({'b', 'c'}) =
  // 0.45) and have a much larger negative cost delta.
  double p_ab = (p_a * size_a + p_b * size_b - 5.0) / size_ab;

  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'a'}), p_a},
          {Segment({'b'}), p_b},
          {Segment({'c'}), p_c},
          {Segment({'a', 'b'}), p_ab},
          {Segment({'b', 'c'}), 0.45},
          {Segment({'a', 'c'}), 0.94},
          {Segment({'a', 'b', 'c'}), 0.95},
      });
  MergeStrategy strategy =
      MergeStrategy::CostBased(ProbabilityProfile(calc), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);

  std::vector<SubsetDefinition> all_pairs_expected = {
      {'a'},
      {'b', 'c'},
      {},
  };

  auto single_base_res = segmenter.CodepointToGlyphSegments(
      roboto.get(), {}, {{'a', 'b'}, {}, {'c'}}, MergeStrategy::None());
  ASSERT_TRUE(single_base_res.ok()) << single_base_res.status();
  GlyphSegmentation single_base_seg = *single_base_res;

  auto all_pairs_res = segmenter.CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}}, strategy);
  ASSERT_TRUE(all_pairs_res.ok()) << all_pairs_res.status();
  EXPECT_EQ(all_pairs_res->Segments(), all_pairs_expected);
  GlyphSegmentation all_pairs_seg = *all_pairs_res;

  auto single_base_costs =
      *segmenter.TotalCosts(roboto.get(), single_base_seg, {calc});
  auto all_pairs_costs =
      *segmenter.TotalCosts(roboto.get(), all_pairs_seg, {calc});
  EXPECT_LT(all_pairs_costs[0].ift_patch_cost,
            single_base_costs[0].ift_patch_cost);
}

TEST_F(ClosureGlyphSegmenterTest,
       AllPairsMerging_CompositeConditionsAndNonInertMerges) {
  // Combines conjunctive ligatures ('f', 'i', 'l'), a 3-segment disjunctive
  // accent condition (0xC1 Aacute, 0xC9 Eacute, 0xCD Iacute), and inert
  // segments ('a', 'b').
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 95},
      {{'f', 'f'}, 85},
      {{'i', 'i'}, 85},
      {{'l', 'l'}, 85},
      {{0xC1, 0xC1}, 70},
      {{0xC9, 0xC9}, 70},
      {{0xCD, 0xCD}, 70},
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {},
      {{'a'}, {'b'}, {'f'}, {'i'}, {'l'}, {0xC1}, {0xC9}, {0xCD}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'f', 'i', 'l', 0xC1, 0xC9, 0xCD},
      {},
      {},
      {},
      {},
      {},
      {},
      {},
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest,
       AllPairsMerging_MinGroupSizeAndOptimizationCutoff) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'a', 'a'}, 95},
      {{'b', 'b'}, 1},
      {{'c', 'c'}, 1},
      {{'d', 'd'}, 1},
      {{'b', 'c'}, 1},
      {{'b', 'd'}, 1},
      {{'c', 'd'}, 1},
  };

  auto strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Bigram(std::move(frequencies)), 75, 2);
  strategy.SetOptimizationCutoffFraction(0.05);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}}, std::move(strategy));
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b'},
      {},
      {'c', 'd'},
      {},
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);
}

TEST_F(ClosureGlyphSegmenterTest, AllPairsMerging_UnicodeRangeMode) {
  auto calc = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {Segment({'b'}), 0.6},
          {Segment({'c'}), 0.6},
          {Segment({'f'}), 0.5},
          {Segment({'i'}), 0.5},
          {Segment({'f', 'i'}), 0.75},
          {Segment({'b', 'c'}), 0.84},
          {Segment({'b', 'f', 'i'}), 0.99},
          {Segment({'c', 'f', 'i'}), 0.99},
          {Segment({'b', 'c', 'f', 'i'}), 0.99},
      });
  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(calc), /*network_overhead_cost=*/0,
      /*min_group_size=*/1);
  strategy.SetUsePatchMerges(false);

  for (uint32_t quality : {0u, 1u}) {
    ClosureGlyphSegmenter ur_seg(quality, quality, DEP_GRAPH_ONLY, resolver,
                                 ift::config::UNICODE_RANGE);
    auto ur_segmentation = ur_seg.CodepointToGlyphSegments(
        roboto.get(), {'a'}, {{'b'}, {'c'}, {'f'}, {'i'}}, strategy);
    ASSERT_TRUE(ur_segmentation.ok()) << ur_segmentation.status();
    for (const auto& cond : ur_segmentation->Conditions()) {
      EXPECT_TRUE(cond.IsExclusive()) << cond.ToString();
    }
  }
}

TEST_F(ClosureGlyphSegmenterTest, AllPairsMerging_Determinism) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 90},  {{'b', 'b'}, 90},
      {{'c', 'c'}, 60},  {{'d', 'd'}, 60},  {{'e', 'e'}, 60},
      {{'f', 'f'}, 50},  {{'i', 'i'}, 50},  {{'l', 'l'}, 50},
      {{0xC1, 0xC1}, 30}, {{0x106, 0x106}, 30},
  };
  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 2);
  strategy.SetOptimizationCutoffFraction(0.0);

  std::vector<SubsetDefinition> inputs = {
      {'a'}, {'b'}, {'c'}, {'d'}, {'e'}, {'f'}, {'i'}, {'l'}, {0xC1}, {0x106},
  };

  auto baseline =
      CodepointToGlyphSegments(roboto.get(), {}, inputs, strategy);
  ASSERT_TRUE(baseline.ok()) << baseline.status();

  for (int run = 0; run < 5; ++run) {
    auto current =
        CodepointToGlyphSegments(roboto.get(), {}, inputs, strategy);
    ASSERT_TRUE(current.ok()) << current.status();
    EXPECT_EQ(current->Segments(), baseline->Segments());
    EXPECT_EQ(current->ToString(), baseline->ToString());
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       ContextualNestedLigature_InitFontMoveDoesNotDropGlyph) {
  hb_face_unique_ptr test_face =
      from_file("ift/common/testdata/Roboto-Regular.contextual-ligature.ttf");
  glyph_id_t gid_onehalf =
      FontHelper::GetNominalGlyph(test_face.get(), 0xBD).value();

  UnicodeFrequencies frequencies{
      {{'/', '/'}, 1000},
      {{'2', '2'}, 1000},
      {{'1', '1'}, 1},
      {{0xBD, 0xBD}, 1},
  };
  auto profile = ProbabilityProfile::Bigram(std::move(frequencies)).value();
  profile.init_font_merge_threshold = 0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile));

  for (auto analysis_mode :
       {DEP_GRAPH_ONLY, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION}) {
    ClosureGlyphSegmenter seg(8, 8, analysis_mode, resolver);
    auto segmentation = seg.CodepointToGlyphSegments(
        test_face.get(), {}, {{'/'}, {'2'}, {'1'}, {0xBD}}, strategy);
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    EXPECT_TRUE(segmentation->InitialFontSegment().codepoints.contains('/'));
    EXPECT_TRUE(segmentation->InitialFontSegment().codepoints.contains('2'));
    EXPECT_FALSE(segmentation->InitialFontSegment().codepoints.contains('1'));
    EXPECT_FALSE(segmentation->InitialFontSegment().codepoints.contains(0xBD));
    EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_onehalf));

    bool found_onehalf = false;
    for (const auto& [_, gids] : segmentation->GidSegments()) {
      if (gids.contains(gid_onehalf)) {
        found_onehalf = true;
        break;
      }
    }
    EXPECT_TRUE(found_onehalf);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       AlwaysTrueGlyphs_InitialSegmentMovedToInitFont) {
  hb_face_unique_ptr test_face =
      from_file("ift/common/testdata/Roboto-Regular.nested-context.ttf");
  glyph_id_t gid_c = FontHelper::GetNominalGlyph(test_face.get(), 'c').value();
  glyph_id_t gid_target = 4;

  for (const auto& [analysis_mode, target_mode] :
       std::vector<std::pair<ift::config::ConditionAnalysisMode,
                             ift::config::TargetMode>>{
           {DEP_GRAPH_ONLY, ift::config::IFT},
           {DEP_GRAPH_ONLY_WITH_SIMPLIFICATION, ift::config::IFT},
           {DEP_GRAPH_ONLY, ift::config::UNICODE_RANGE},
       }) {
    ClosureGlyphSegmenter seg(8, 8, analysis_mode, resolver, target_mode);
    auto segmentation = seg.CodepointToGlyphSegments(
        test_face.get(), {'a', 'b'}, {{'c'}}, MergeStrategy::None());
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    // gid_target's condition is overestimated by dep graph to always true (due
    // to nested context lookups), so it should be in the initial
    // font despite not being specified in the initial segment.
    EXPECT_FALSE(segmentation->InitialFontSegment().gids.contains(gid_target));
    EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_target));
    auto plan = segmentation->ToSegmentationPlanProto();
    ift::common::GlyphSet plan_init_glyphs;
    plan_init_glyphs.insert(plan.initial_glyphs().values().begin(),
                            plan.initial_glyphs().values().end());
    EXPECT_TRUE(plan_init_glyphs.contains(gid_target));

    bool found_c = false;
    for (const auto& [_, gids] : segmentation->GidSegments()) {
      EXPECT_FALSE(gids.contains(gid_target));
      if (gids.contains(gid_c)) {
        found_c = true;
      }
    }
    EXPECT_TRUE(found_c);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       AlwaysTrueGlyphs_InitFontMoveDoesNotDropGlyph) {
  hb_face_unique_ptr test_face =
      from_file("ift/common/testdata/Roboto-Regular.nested-context.ttf");
  glyph_id_t gid_c = FontHelper::GetNominalGlyph(test_face.get(), 'c').value();
  glyph_id_t gid_target = 4;

  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 1000},
      {{'b', 'b'}, 1000},
      {{'c', 'c'}, 1},
  };
  auto profile = ProbabilityProfile::Bigram(std::move(frequencies)).value();
  profile.init_font_merge_threshold = 0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile));

  for (auto analysis_mode :
       {DEP_GRAPH_ONLY, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION}) {
    ClosureGlyphSegmenter seg(8, 8, analysis_mode, resolver);
    auto segmentation = seg.CodepointToGlyphSegments(
        test_face.get(), {}, {{'a'}, {'b'}, {'c'}}, strategy);
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    // gid_target's condition is overestimated by dep graph to always true (due
    // to nested context lookups), so it should be in the initial
    // font despite not being specified in the initial segment.
    EXPECT_TRUE(segmentation->InitialFontSegment().codepoints.contains('a'));
    EXPECT_TRUE(segmentation->InitialFontSegment().codepoints.contains('b'));
    EXPECT_FALSE(segmentation->InitialFontSegment().codepoints.contains('c'));
    EXPECT_FALSE(segmentation->InitialFontSegment().gids.contains(gid_target));
    EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_target));
    auto plan = segmentation->ToSegmentationPlanProto();
    ift::common::GlyphSet plan_init_glyphs;
    plan_init_glyphs.insert(plan.initial_glyphs().values().begin(),
                            plan.initial_glyphs().values().end());
    EXPECT_TRUE(plan_init_glyphs.contains(gid_target));

    bool found_c = false;
    for (const auto& [_, gids] : segmentation->GidSegments()) {
      EXPECT_FALSE(gids.contains(gid_target));
      if (gids.contains(gid_c)) {
        found_c = true;
      }
    }
    EXPECT_TRUE(found_c);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       EmptyGlyphsExcludedInIftMode_IncludedInUnicodeRangeMode) {
  // In Roboto-Regular.ttf: ' ' -> gid 4 (empty glyf), 'a' -> gid 69, 'b' ->
  // gid 70.
  constexpr glyph_id_t gid_space = 4;
  constexpr glyph_id_t gid_a = 69;
  constexpr glyph_id_t gid_b = 70;

  auto contains_gid = [](const GlyphSegmentation& seg, glyph_id_t gid) {
    for (const auto& [_, gids] : seg.GidSegments()) {
      if (gids.contains(gid)) {
        return true;
      }
    }
    return false;
  };

  // IFT mode without merging.
  {
    auto seg = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, {{' '}, {'a'}, {'b'}}, MergeStrategy::None());
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_FALSE(seg->InitialFontGlyphClosure().contains(gid_space));
    EXPECT_FALSE(contains_gid(*seg, gid_space));
    EXPECT_TRUE(contains_gid(*seg, gid_a));
    EXPECT_TRUE(contains_gid(*seg, gid_b));
    EXPECT_EQ(seg->GidSegments().size(), 2);
  }

  // IFT mode with cost-based merging.
  {
    UnicodeFrequencies frequencies{
        {{' ', ' '}, 100},
        {{'a', 'a'}, 95},
        {{'b', 'b'}, 50},
    };
    auto profile = ProbabilityProfile::Bigram(std::move(frequencies)).value();
    MergeStrategy strategy =
        MergeStrategy::CostBased(std::move(profile), 75, 1);
    auto seg = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, {{' '}, {'a'}, {'b'}}, strategy);
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_FALSE(seg->InitialFontGlyphClosure().contains(gid_space));
    EXPECT_FALSE(contains_gid(*seg, gid_space));
    EXPECT_TRUE(contains_gid(*seg, gid_a));
    EXPECT_TRUE(contains_gid(*seg, gid_b));
  }

  // IFT mode with heuristic merging.
  {
    auto seg = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, {{' '}, {'a'}, {'b'}}, MergeStrategy::Heuristic(500));
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_FALSE(seg->InitialFontGlyphClosure().contains(gid_space));
    EXPECT_FALSE(contains_gid(*seg, gid_space));
    EXPECT_TRUE(contains_gid(*seg, gid_a));
    EXPECT_TRUE(contains_gid(*seg, gid_b));
  }

  // UNICODE_RANGE mode includes empty glyphs in patches.
  {
    ClosureGlyphSegmenter ur_seg(8, 8, DEP_GRAPH_ONLY, resolver,
                                 ift::config::UNICODE_RANGE);
    auto seg = ur_seg.CodepointToGlyphSegments(
        roboto.get(), {}, {{' '}, {'a'}, {'b'}}, MergeStrategy::None());
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_FALSE(seg->InitialFontGlyphClosure().contains(gid_space));
    EXPECT_TRUE(contains_gid(*seg, gid_space));
    EXPECT_TRUE(contains_gid(*seg, gid_a));
    EXPECT_TRUE(contains_gid(*seg, gid_b));
    EXPECT_EQ(seg->GidSegments().size(), 3);
  }
}

TEST_F(ClosureGlyphSegmenterTest, EmptyGlyfWithNonEmptyGvarKeptInIftMode) {
  hb_face_unique_ptr roboto_vf =
      from_file("ift/common/testdata/Roboto[wdth,wght].ttf");
  // U+0002 -> gid 2 (empty in both glyf and gvar)
  // ' '    -> gid 4 (empty in glyf, non-empty in gvar)
  // 'a'    -> gid 69 (non-empty in both)
  auto seg = segmenter.CodepointToGlyphSegments(
      roboto_vf.get(), {}, {{0x0002}, {' '}, {'a'}}, MergeStrategy::None());
  ASSERT_TRUE(seg.ok()) << seg.status();

  ift::common::GlyphSet placed;
  for (const auto& [_, gids] : seg->GidSegments()) {
    placed.union_set(gids);
  }
  EXPECT_FALSE(seg->InitialFontGlyphClosure().contains(2));
  EXPECT_FALSE(placed.contains(2));
  EXPECT_TRUE(placed.contains(4));
  EXPECT_TRUE(placed.contains(69));
}

TEST_F(ClosureGlyphSegmenterTest,
       AllNonInitGlyphsEmpty_ProducesZeroPatchesInIftMode) {
  // Both 0x20 (gid 4) and 0xA0 (gid 632) have empty glyf data in Roboto.
  std::vector<SubsetDefinition> defs = {{0x20}, {0xA0}};

  // MergeStrategy::None()
  {
    auto seg = segmenter.CodepointToGlyphSegments(roboto.get(), {}, defs,
                                                  MergeStrategy::None());
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_TRUE(seg->GidSegments().empty());
    EXPECT_TRUE(seg->Conditions().empty());
    EXPECT_EQ(seg->InitialFontGlyphClosure(), (ift::common::GlyphSet{0}));
  }

  // Heuristic merge strategy
  {
    auto seg = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, defs, MergeStrategy::Heuristic(500));
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_TRUE(seg->GidSegments().empty());
    EXPECT_TRUE(seg->Conditions().empty());
  }

  // Cost-based merge strategy with brotli_quality = 0
  {
    UnicodeFrequencies frequencies{
        {{0x20, 0x20}, 100},
        {{0xA0, 0xA0}, 50},
    };
    auto profile = ProbabilityProfile::Bigram(std::move(frequencies)).value();
    MergeStrategy strategy =
        MergeStrategy::CostBased(std::move(profile), 75, 1);
    ClosureGlyphSegmenter zero_q_seg(0, 0, DEP_GRAPH_ONLY, resolver);
    auto seg =
        zero_q_seg.CodepointToGlyphSegments(roboto.get(), {}, defs, strategy);
    ASSERT_TRUE(seg.ok()) << seg.status();
    EXPECT_TRUE(seg->GidSegments().empty());
    EXPECT_TRUE(seg->Conditions().empty());
  }
}

TEST_F(ClosureGlyphSegmenterTest, CFF2EmptyGlyphsExcludedInIftMode) {
  // NotoSansJP-VF.empty-glyph.otf contains:
  //   gid 0 (.notdef): 0-byte charstring
  //   gid 1 (space, U+0020): 0-byte charstring
  //   gid 2 (A, U+0041): 96-byte charstring
  hb_face_unique_ptr cff2_face =
      from_file("ift/common/testdata/NotoSansJP-VF.empty-glyph.otf");

  // IFT mode excludes empty CFF2 gid 1.
  {
    auto seg = segmenter.CodepointToGlyphSegments(
        cff2_face.get(), {}, {{0x20}, {'A'}}, MergeStrategy::None());
    ASSERT_TRUE(seg.ok()) << seg.status();
    ift::common::GlyphSet placed;
    for (const auto& [_, gids] : seg->GidSegments()) {
      placed.union_set(gids);
    }
    EXPECT_FALSE(seg->InitialFontGlyphClosure().contains(1));
    EXPECT_FALSE(placed.contains(1));
    EXPECT_TRUE(placed.contains(2));
  }

  // UNICODE_RANGE mode retains empty CFF2 gid 1.
  {
    ClosureGlyphSegmenter ur_seg(8, 8, DEP_GRAPH_ONLY, resolver,
                                 ift::config::UNICODE_RANGE);
    auto seg = ur_seg.CodepointToGlyphSegments(
        cff2_face.get(), {}, {{0x20}, {'A'}}, MergeStrategy::None());
    ASSERT_TRUE(seg.ok()) << seg.status();
    ift::common::GlyphSet placed;
    for (const auto& [_, gids] : seg->GidSegments()) {
      placed.union_set(gids);
    }
    EXPECT_TRUE(placed.contains(1));
    EXPECT_TRUE(placed.contains(2));
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_HighProbEmptyGlyphMoved_LowProbEmptyGlyphDropped) {
  // In Roboto-Regular.ttf:
  //   0x20 (' ') -> gid 4 (empty glyf)
  //   0xA0 (NBSP) -> gid 632 (empty glyf)
  //   'a' -> gid 69, 'b' -> gid 70, 'c' -> gid 71 (non-empty glyf)
  for (uint32_t brotli_q : {8u, 0u}) {
    UnicodeFrequencies frequencies{
        {{0x20, 0x20}, 100}, {{'a', 'a'}, 100}, {{'b', 'b'}, 50},
        {{'c', 'c'}, 50},    {{'b', 'c'}, 50},  {{0xA0, 0xA0}, 1},
    };

    auto profile = ProbabilityProfile::Bigram(std::move(frequencies)).value();
    profile.init_font_merge_threshold = -160;
    MergeStrategy strategy = MergeStrategy::CostBased(
        std::move(profile), /*network_overhead_cost=*/200);

    ClosureGlyphSegmenter seg(brotli_q, brotli_q, DEP_GRAPH_ONLY, resolver);
    std::vector<SubsetDefinition> input_segments = {
        {0x20}, {'a'}, {'b'}, {'c'}, {0xA0},
    };
    SegmentSet all;
    all.insert_range(0, input_segments.size() - 1);
    btree_map<SegmentSet, MergeStrategy> merge_groups = {{all, strategy}};

    auto segmentation = seg.CodepointToGlyphSegments(
        roboto.get(), {}, input_segments, merge_groups);
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
              (ift::common::CodepointSet{0x20, 'a'}));
    EXPECT_EQ(segmentation->InitialFontGlyphClosure(),
              (ift::common::GlyphSet{0, 4, 69}));

    std::vector<SubsetDefinition> expected_segments = {
        {}, {}, {'b', 'c'}, {}, {0xA0},
    };
    EXPECT_EQ(segmentation->Segments(), expected_segments);
    EXPECT_EQ(segmentation->ToString(),
              R"(initial font: { gid0, gid4, gid69 }
p0: { gid70, gid71 }
if (s2) then p0
)");

    // Verify table-keyed segment generation excludes ' ' and 'a' (now in init
    // font) while keeping 'b', 'c', and unmoved empty-glyph 0xA0.
    ift::config::SegmentationPlan plan =
        segmentation->ToSegmentationPlanProto();
    ASSERT_TRUE(ClosureGlyphSegmenter::AddTableKeyedSegments(
                    plan, merge_groups, input_segments,
                    segmentation->InitialFontSegment(),
                    ift::config::FROM_FREQ_DATA)
                    .ok());
    ASSERT_EQ(plan.non_glyph_segments_size(), 1);
    uint32_t tk_id = plan.non_glyph_segments(0).values(0);
    const auto& tk_cps = plan.segments().at(tk_id).codepoints().values();
    ift::common::CodepointSet actual_tk_cps;
    actual_tk_cps.insert(tk_cps.begin(), tk_cps.end());
    EXPECT_EQ(actual_tk_cps, (ift::common::CodepointSet{'b', 'c', 0xA0}));
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_CFF2EmptyGlyphMovedWhenHighProb) {
  hb_face_unique_ptr cff2_face =
      from_file("ift/common/testdata/NotoSansJP-VF.empty-glyph.otf");

  UnicodeFrequencies frequencies{
      {{0x20, 0x20}, 1000},
      {{'A', 'A'}, 1},
  };
  auto profile = ProbabilityProfile::Bigram(std::move(frequencies)).value();
  profile.init_font_merge_threshold = -160;
  MergeStrategy strategy = MergeStrategy::CostBased(
      std::move(profile), /*network_overhead_cost=*/200);

  auto seg = segmenter.CodepointToGlyphSegments(cff2_face.get(), {},
                                                {{0x20}, {'A'}}, strategy);
  ASSERT_TRUE(seg.ok()) << seg.status();

  EXPECT_EQ(seg->InitialFontSegment().codepoints,
            (ift::common::CodepointSet{0x20}));
  EXPECT_EQ(seg->InitialFontGlyphClosure(), (ift::common::GlyphSet{0, 1}));
  EXPECT_EQ(seg->ToString(),
            R"(initial font: { gid0, gid1 }
p0: { gid2 }
if (s1) then p0
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_EmptyGlyphConsidersExpandedClosureCost) {
  // Roboto-Regular.empty-closure.ttf contains:
  //   gid 0 (.notdef): empty
  //   gid 1 (space, U+0020): empty glyf
  //   gid 2, gid 4 (unencoded): non-empty glyf outlines, produced via default
  //     'ccmp' by both (space -> gid 2, gid 4) and (a -> gid 2, gid 4)
  //   gid 3 ('a', U+0061): non-empty glyf
  hb_face_unique_ptr test_face =
      from_file("ift/common/testdata/Roboto-Regular.empty-closure.ttf");

  // 1. At P(' ') = 0.55 with threshold -30 (network overhead 75), an isolated
  // empty space glyph in Roboto-Regular.ttf moves to the initial font, whereas
  // in test_face moving gid 1 expands closure to include non-empty {gid 2,
  // gid 4}, increasing the cost delta above -30 so ' ' is not moved (and gid 1
  // is subsequently excluded).
  {
    UnicodeFrequencies frequencies{
        {{0x20, 0x20}, 55},
        {{'a', 'a'}, 1},
        {{'z', 'z'}, 100},  // sets total document count = 100 -> P(' ') = 0.55
    };
    auto profile = ProbabilityProfile::Unigram(std::move(frequencies)).value();
    profile.init_font_merge_threshold = -30;
    MergeStrategy strategy =
        MergeStrategy::CostBased(std::move(profile), 75, 1);

    auto roboto_seg = segmenter.CodepointToGlyphSegments(
        roboto.get(), {}, {{0x20}, {'a'}}, strategy);
    ASSERT_TRUE(roboto_seg.ok()) << roboto_seg.status();
    EXPECT_TRUE(roboto_seg->InitialFontSegment().codepoints.contains(0x20));

    auto closure_seg = segmenter.CodepointToGlyphSegments(
        test_face.get(), {}, {{0x20}, {'a'}}, strategy);
    ASSERT_TRUE(closure_seg.ok()) << closure_seg.status();
    EXPECT_FALSE(closure_seg->InitialFontSegment().codepoints.contains(0x20));
    EXPECT_EQ(closure_seg->ToString(),
              R"(initial font: { gid0, gid1 }
p0: { gid3 }
p1: { gid2, gid4 }
if (s1) then p0
if ((s0 OR s1)) then p1
)");
  }

  // 2. At P(' ') = 1.0, the savings outweigh {gid 2, gid 4}'s outline size, so
  // ' ' (and expanded closure {gid 2, gid 4}) moves into the initial font.
  {
    UnicodeFrequencies frequencies{
        {{0x20, 0x20}, 100},
        {{'a', 'a'}, 1},
    };
    auto profile = ProbabilityProfile::Unigram(std::move(frequencies)).value();
    profile.init_font_merge_threshold = -30;
    MergeStrategy strategy =
        MergeStrategy::CostBased(std::move(profile), 75, 1);

    auto closure_seg = segmenter.CodepointToGlyphSegments(
        test_face.get(), {}, {{0x20}, {'a'}}, strategy);
    ASSERT_TRUE(closure_seg.ok()) << closure_seg.status();
    EXPECT_EQ(closure_seg->InitialFontSegment().codepoints,
              (ift::common::CodepointSet{0x20}));
    EXPECT_EQ(closure_seg->InitialFontGlyphClosure(),
              (ift::common::GlyphSet{0, 1, 2, 4}));
    EXPECT_EQ(closure_seg->ToString(),
              R"(initial font: { gid0, gid1, gid2, gid4 }
p0: { gid3 }
if (s1) then p0
)");
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       MoveGlyphsAndSegmentsToInitFontWithoutClosureExpansion) {
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, {{{'a'}}, {{'f'}}, {{'i'}}}, DEP_GRAPH_ONLY, 8, 8,
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = *context_or;

  glyph_id_t gid_a = FontHelper::GetNominalGlyph(roboto.get(), 'a').value();
  glyph_id_t gid_f = FontHelper::GetNominalGlyph(roboto.get(), 'f').value();
  glyph_id_t gid_i = FontHelper::GetNominalGlyph(roboto.get(), 'i').value();
  // 'fi' ligature in Roboto-Regular.ttf
  constexpr glyph_id_t gid_fi = 444;

  ASSERT_TRUE(context->MoveGlyphsToInitFont({gid_a, gid_f, gid_i}).ok());
  context->AddToInitFontSegment({'a', 'f', 'i'});
  ASSERT_TRUE(context->ClearUnusedInitSegments({0}).ok());

  // Conjunctive 'fi' condition (s1 AND s2) must remain unweakened even though
  // gid_f, gid_i, 'f', and 'i' were moved to the initial font.
  ActivationCondition fi_cond = ActivationCondition::and_segments({1, 2}, 0);
  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(fi_cond));
  EXPECT_TRUE(
      context->glyph_groupings.ConditionsAndGlyphs().at(fi_cond).contains(
          gid_fi));

  // ValidateIncrementalGroupings preserves both the frozen closure baseline and
  // the non-closured moves/cleared segments.
  EXPECT_TRUE(context->ValidateIncrementalGroupings().ok());

  // ToGlyphSegmentation validates closure conditions via ComputeExceptSegment.
  auto segmentation_or = context->ToGlyphSegmentation();
  ASSERT_TRUE(segmentation_or.ok()) << segmentation_or.status();
  const GlyphSegmentation& segmentation = *segmentation_or;

  EXPECT_EQ(segmentation.InitialFontSegment().codepoints,
            (CodepointSet{'a', 'f', 'i'}));
  EXPECT_TRUE(segmentation.InitialFontGlyphClosure().contains(gid_a));
  EXPECT_TRUE(segmentation.InitialFontGlyphClosure().contains(gid_f));
  EXPECT_TRUE(segmentation.InitialFontGlyphClosure().contains(gid_i));
  EXPECT_FALSE(segmentation.InitialFontGlyphClosure().contains(gid_fi));
  EXPECT_EQ(segmentation.Segments(),
            (std::vector<SubsetDefinition>{{}, {'f'}, {'i'}}));

  ift::config::SegmentationPlan plan = segmentation.ToSegmentationPlanProto();
  CodepointSet plan_init_cps;
  plan_init_cps.insert(plan.initial_codepoints().values().begin(),
                       plan.initial_codepoints().values().end());
  EXPECT_EQ(plan_init_cps, (CodepointSet{'a', 'f', 'i'}));

  ift::common::GlyphSet plan_init_gids;
  plan_init_gids.insert(plan.initial_glyphs().values().begin(),
                        plan.initial_glyphs().values().end());
  EXPECT_TRUE(plan_init_gids.contains(gid_a));
  EXPECT_TRUE(plan_init_gids.contains(gid_f));
  EXPECT_TRUE(plan_init_gids.contains(gid_i));
  EXPECT_FALSE(plan_init_gids.contains(gid_fi));

  EXPECT_FALSE(plan.segments().contains(0));
  EXPECT_TRUE(plan.segments().contains(1));
  EXPECT_TRUE(plan.segments().contains(2));
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_MovingOneLigatureInputPreservesConjunctiveCondition) {
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'f', 'f'}, 100},
      {{'i', 'i'}, 1},
  };
  auto profile = ProbabilityProfile::Unigram(std::move(frequencies)).value();
  profile.init_font_merge_threshold = -10.0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);

  auto segmentation =
      CodepointToGlyphSegments(roboto.get(), {}, {{'f'}, {'i'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  glyph_id_t gid_f = FontHelper::GetNominalGlyph(roboto.get(), 'f').value();
  glyph_id_t gid_i = FontHelper::GetNominalGlyph(roboto.get(), 'i').value();
  constexpr glyph_id_t gid_fi = 444;
  constexpr glyph_id_t gid_ffi = 446;

  EXPECT_EQ(segmentation->InitialFontSegment().codepoints, (CodepointSet{'f'}));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_f));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_i));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_fi));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_ffi));

  std::vector<SubsetDefinition> expected_segments = {{'f'}, {'i'}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);
  EXPECT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid74 }
p0: { gid77 }
p1: { gid444, gid446 }
if (s1) then p0
if (s0 AND s1) then p1
)");
}

TEST_F(
    ClosureGlyphSegmenterTest,
    InitFontMerging_MovingBothLigatureInputsPromotesCodepointsAndKeepsSegmentsActive) {
  auto calculator = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {{{'a'}}, 0.99},
          {{{'f'}}, 0.65},
          {{{'i'}}, 0.65},
      });
  ProbabilityProfile profile(calculator);
  profile.init_font_merge_threshold = -10.0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {{'a'}, {'f'}, {'i'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  glyph_id_t gid_a = FontHelper::GetNominalGlyph(roboto.get(), 'a').value();
  glyph_id_t gid_f = FontHelper::GetNominalGlyph(roboto.get(), 'f').value();
  glyph_id_t gid_i = FontHelper::GetNominalGlyph(roboto.get(), 'i').value();
  constexpr glyph_id_t gid_fi = 444;
  constexpr glyph_id_t gid_ffi = 446;

  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{'a', 'f', 'i'}));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_a));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_f));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_i));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_fi));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_ffi));

  // 'a' (s0) has no remaining patches so it is cleared, while 'f' (s1) and 'i'
  // (s2) remain active for p0 (s1 AND s2).
  std::vector<SubsetDefinition> expected_segments = {{}, {'f'}, {'i'}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);
  EXPECT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69, gid74, gid77 }
p0: { gid444, gid446 }
if (s1 AND s2) then p0
)");

  ift::config::SegmentationPlan plan = segmentation->ToSegmentationPlanProto();
  EXPECT_FALSE(plan.segments().contains(0));
  EXPECT_TRUE(plan.segments().contains(1));
  EXPECT_TRUE(plan.segments().contains(2));
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_UnmovedDisjunctivePatchPreventsSegmentPromotion) {
  glyph_id_t gid_a = FontHelper::GetNominalGlyph(roboto.get(), 'a').value();
  glyph_id_t gid_aacute =
      FontHelper::GetNominalGlyph(roboto.get(), 0x00E1).value();

  // 1. Direct check via SegmentationContext::PromoteInitFontSegments: moving
  // s0's exclusive glyph and shared (s0 OR s2) accent glyphs leaves s0 with no
  // exclusive glyphs, while unmoved (s0 OR s1) -> {gid_a} keeps 0x00E1 out
  // of InitFontSegment until gid_a also moves.
  {
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, {{{0x00E1}}, {{'a'}}, {{0x00E9}}}, DEP_GRAPH_ONLY, 8,
        8, resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = std::move(*context_or);

    ActivationCondition a_shared_cond =
        ActivationCondition::or_segments({0, 1}, 0);
    ASSERT_TRUE(
        context->glyph_groupings.ConditionsAndGlyphs().contains(a_shared_cond));
    EXPECT_TRUE(context->glyph_groupings.ConditionsAndGlyphs()
                    .at(a_shared_cond)
                    .contains(gid_a));

    ift::common::GlyphSet s0_non_a_glyphs;
    for (const ActivationCondition* cond :
         context->glyph_groupings.TriggeringSegmentToConditions(0)) {
      if (*cond != a_shared_cond) {
        s0_non_a_glyphs.union_set(
            context->glyph_groupings.ConditionsAndGlyphs().at(*cond));
      }
    }
    ASSERT_TRUE(s0_non_a_glyphs.contains(gid_aacute));
    ASSERT_TRUE(context->MoveGlyphsToInitFont(s0_non_a_glyphs).ok());
    ASSERT_TRUE(context->glyph_groupings.ExclusiveGlyphs(0).empty());

    ASSERT_TRUE(context->PromoteInitFontSegments({0, 1, 2}).ok());
    EXPECT_FALSE(
        context->SegmentationInfo().InitFontSegment().codepoints.contains(
            0x00E1));
    EXPECT_FALSE(
        context->SegmentationInfo().InitFontSegment().codepoints.contains('a'));
    EXPECT_EQ(
        context->SegmentationInfo().Segments().at(0).Definition().codepoints,
        (CodepointSet{0x00E1}));

    ASSERT_TRUE(context->MoveGlyphsToInitFont({gid_a}).ok());
    ASSERT_TRUE(context->PromoteInitFontSegments({0, 1, 2}).ok());
    EXPECT_TRUE(
        context->SegmentationInfo().InitFontSegment().codepoints.contains(
            0x00E1));
    EXPECT_TRUE(
        context->SegmentationInfo().InitFontSegment().codepoints.contains('a'));
    EXPECT_TRUE(
        context->SegmentationInfo().Segments().at(0).Definition().Empty());
    EXPECT_TRUE(
        context->SegmentationInfo().Segments().at(1).Definition().Empty());
  }

  // 2. End-to-end check: moving s0's exclusive glyph (gid 1) leaves shared
  // {gid 2, gid 4} unmoved under (s0 OR s1), which prevents promoting 0x20.
  {
    hb_face_unique_ptr test_face =
        from_file("ift/common/testdata/Roboto-Regular.empty-closure.ttf");
    UnicodeFrequencies frequencies{
        {{0x20, 0x20}, 55},
        {{'a', 'a'}, 1},
        {{'z', 'z'}, 100},
    };
    auto profile = ProbabilityProfile::Unigram(std::move(frequencies)).value();
    profile.init_font_merge_threshold = -30.0;
    MergeStrategy strategy =
        MergeStrategy::CostBased(std::move(profile), 75, 1);

    auto segmentation = segmenter.CodepointToGlyphSegments(
        test_face.get(), {}, {{0x20}, {'a'}}, strategy);
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(1));
    EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(2));
    EXPECT_FALSE(segmentation->InitialFontSegment().codepoints.contains(0x20));
    EXPECT_EQ(segmentation->Segments().at(0).codepoints, (CodepointSet{0x20}));
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_GposOnlyAndUnmovedOptionalFeaturesNotPromoted) {
  SubsetDefinition cpsp;
  cpsp.feature_tags.insert(HB_TAG('c', 'p', 's', 'p'));
  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));

  auto calculator = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {{{0x20}}, 1.0},
          {{{0xA0}}, 0.01},
          {Segment{cpsp}, 1.0},
          {Segment{smcp}, 1.0},
          {{{'a'}}, 0.01},
          {{{0xA0, 'a'}}, 0.02},
      });
  ProbabilityProfile profile(calculator);
  profile.init_font_merge_threshold = -50.0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{0x20}, {0xA0}, cpsp, smcp, {'a'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  // High-probability empty-glyph 0x20 is promoted and cleared. Low-probability
  // 0xA0, GPOS-only cpsp (P = 1.0), and unmoved optional GSUB feature smcp
  // (P = 1.0) are not promoted or cleared.
  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{0x20}));
  EXPECT_TRUE(segmentation->InitialFontSegment().feature_tags.empty());
  ASSERT_EQ(segmentation->Segments().size(), 5);
  auto count_segment = [&](const SubsetDefinition& def) {
    int count = 0;
    for (const SubsetDefinition& s : segmentation->Segments()) {
      if (s == def) {
        ++count;
      }
    }
    return count;
  };
  EXPECT_EQ(count_segment(SubsetDefinition{}), 1);
  EXPECT_EQ(count_segment(SubsetDefinition{0xA0}), 1);
  EXPECT_EQ(count_segment(cpsp), 1);
  EXPECT_EQ(count_segment(smcp), 1);
  EXPECT_EQ(count_segment(SubsetDefinition{'a'}), 1);
}

TEST_F(
    ClosureGlyphSegmenterTest,
    InitFontMerging_ZeroExclusiveGlyphSegmentsMergeForOptionalFeaturePatches) {
  SubsetDefinition smcp;
  smcp.feature_tags.insert(HB_TAG('s', 'm', 'c', 'p'));

  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 98}, {{'b', 'b'}, 98},
      {{'c', 'c'}, 98},  {{'d', 'd'}, 98}, {{'z', 'z'}, 1},
  };
  auto profile = ProbabilityProfile::Unigram(std::move(frequencies)).value();
  profile.init_font_merge_threshold = -70.0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 4);
  strategy.SetUsePatchMerges(false);

  auto segmentation = CodepointToGlyphSegments(
      roboto.get(), {}, {{'a'}, {'b'}, {'c'}, {'d'}, {'z'}, smcp}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{'a', 'b', 'c', 'd'}));
  EXPECT_TRUE(segmentation->InitialFontSegment().feature_tags.empty());

  glyph_id_t gid_a = FontHelper::GetNominalGlyph(roboto.get(), 'a').value();
  glyph_id_t gid_b = FontHelper::GetNominalGlyph(roboto.get(), 'b').value();
  glyph_id_t gid_c = FontHelper::GetNominalGlyph(roboto.get(), 'c').value();
  glyph_id_t gid_d = FontHelper::GetNominalGlyph(roboto.get(), 'd').value();
  glyph_id_t gid_z = FontHelper::GetNominalGlyph(roboto.get(), 'z').value();

  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_a));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_b));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_c));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_d));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_z));

  // 'a'..'d' (zero exclusive glyphs) merge via AllPairsMerger into a single
  // segment while staying separate from 'z' (which still has an exclusive
  // patch).
  std::vector<SubsetDefinition> expected_segments = {
      {'a', 'b', 'c', 'd'}, {}, {}, {}, {'z'}, smcp,
  };
  EXPECT_EQ(segmentation->Segments(), expected_segments);

  // Patches: one exclusive patch for 'z', one consolidated (s0 AND s5) patch
  // for a.smcp..d.smcp, and one (s4 AND s5) patch for z.smcp.
  EXPECT_EQ(segmentation->GidSegments().size(), 3);
  bool saw_z_patch = false;
  bool saw_abcd_smcp_patch = false;
  bool saw_z_smcp_patch = false;
  for (const auto& cond : segmentation->Conditions()) {
    const auto& glyphs = segmentation->GidSegments().at(cond.activated());
    EXPECT_FALSE(glyphs.intersects(segmentation->InitialFontGlyphClosure()));
    if (cond == ActivationCondition::exclusive_segment(4, cond.activated())) {
      saw_z_patch = true;
      EXPECT_EQ(glyphs, (ift::common::GlyphSet{gid_z}));
    } else if (cond ==
               ActivationCondition::and_segments({0, 5}, cond.activated())) {
      saw_abcd_smcp_patch = true;
      EXPECT_EQ(glyphs.size(), 4u);
    } else if (cond ==
               ActivationCondition::and_segments({4, 5}, cond.activated())) {
      saw_z_smcp_patch = true;
      EXPECT_EQ(glyphs.size(), 1u);
    } else {
      ADD_FAILURE() << "Unexpected condition: " << cond.ToString();
    }
  }
  EXPECT_TRUE(saw_z_patch);
  EXPECT_TRUE(saw_abcd_smcp_patch);
  EXPECT_TRUE(saw_z_smcp_patch);
}

TEST_F(
    ClosureGlyphSegmenterTest,
    InitFontMerging_CompositeCandidatesDoNotMixExclusiveAndNoExclusiveSegments) {
  // 1. Cost-based QueueCompositeCandidates and CollectCompositeCandidateMerges
  // must not merge moved zero-exclusive-glyph segments ('/', '2') with
  // unmoved exclusive-patch segment ('1') despite min_group_size = 4.
  {
    hb_face_unique_ptr test_face =
        from_file("ift/common/testdata/Roboto-Regular.contextual-ligature.ttf");
    glyph_id_t gid_slash =
        FontHelper::GetNominalGlyph(test_face.get(), '/').value();
    glyph_id_t gid_two =
        FontHelper::GetNominalGlyph(test_face.get(), '2').value();
    glyph_id_t gid_one =
        FontHelper::GetNominalGlyph(test_face.get(), '1').value();

    UnicodeFrequencies frequencies{
        {{'/', '/'}, 1000},
        {{'2', '2'}, 1000},
        {{'1', '1'}, 1},
    };
    auto profile = ProbabilityProfile::Unigram(std::move(frequencies)).value();
    profile.init_font_merge_threshold = -10.0;
    MergeStrategy strategy =
        MergeStrategy::CostBased(std::move(profile), 75, 4);
    strategy.SetUsePatchMerges(false);

    auto segmentation = segmenter.CodepointToGlyphSegments(
        test_face.get(), {}, {{'/'}, {'2'}, {'1'}}, strategy);
    ASSERT_TRUE(segmentation.ok()) << segmentation.status();

    EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
              (CodepointSet{'/', '2'}));
    EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_slash));
    EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_two));
    EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_one));

    std::vector<SubsetDefinition> expected_segments = {
        {'/'},
        {'2'},
        {'1'},
    };
    EXPECT_EQ(segmentation->Segments(), expected_segments);
  }

  // 2. Heuristic TryMergingACompositeCondition skips composite merges that mix
  // exclusive-glyph segment 'i' (s0) with zero-exclusive-glyph segment 'f'
  // (s2), merging s0 with base segment 'a' (s1) instead.
  {
    glyph_id_t gid_f = FontHelper::GetNominalGlyph(roboto.get(), 'f').value();
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, {{{'i'}}, {{'a'}}, {{'f'}}}, DEP_GRAPH_ONLY, 8, 8,
        resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = *context_or;

    ASSERT_TRUE(context->MoveGlyphsToInitFont({gid_f}).ok());
    context->AddToInitFontSegment({'f'});

    SegmentSet all{0, 1, 2};
    Merger merger =
        *Merger::New(context, MergeStrategy::Heuristic(10000), all, all);
    while (true) {
      auto modified = merger.TryNextMerge();
      ASSERT_TRUE(modified.ok()) << modified.status();
      if (!modified->has_value()) {
        break;
      }
      ASSERT_TRUE(context->ReprocessChanged(**modified).ok());
    }

    auto segmentation_or = context->ToGlyphSegmentation();
    ASSERT_TRUE(segmentation_or.ok()) << segmentation_or.status();
    std::vector<SubsetDefinition> expected_segments = {
        {'a', 'i'},
        {},
        {'f'},
    };
    EXPECT_EQ(segmentation_or->Segments(), expected_segments);
  }
}

TEST_F(ClosureGlyphSegmenterTest,
       MultiMergeGroup_SharedOutOfScopeClausePatchMerge) {
  // Segments s0..s3 form Group 1 (cost-based) and s4 forms Group 2 (None):
  //   'A' (s0): (s0 OR s2) -> gid37
  //   'C' (s1): (s1 OR s3) -> gid39
  //   acute mark (gid117, gid169): (s2 OR s3 OR s4)  [out-of-scope for Group 1]
  //   Aacute (gid640): ((s0 OR s2) AND (s2 OR s3 OR s4))
  //   Cacute (gid700): ((s1 OR s3) AND (s2 OR s3 OR s4))
  //   Eacute + 'E' (gid41, gid648): (s4)
  // High probabilities on 'A'/'C' and low probabilities on 0xC1/0x106 keep all
  // segment merges unfavorable (e.g. merging s0 and s2 would promote the
  // acute mark from P~0.02 to P~0.99), isolating the effect of patch merging on
  // Aacute and Cacute across the shared out-of-scope clause (s2 OR s3 OR s4).
  std::vector<SubsetDefinition> inputs = {
      {'A'}, {'C'}, {0xC1}, {0x106}, {0xC9},
  };

  auto run_with_patch_merges = [&](bool use_patch_merges) {
    UnicodeFrequencies frequencies{
        {{' ', ' '}, 1000}, {{'A', 'A'}, 990},    {{'C', 'C'}, 990},
        {{0xC1, 0xC1}, 10}, {{0x106, 0x106}, 10},
    };
    MergeStrategy group1 = MergeStrategy::CostBased(
        *ProbabilityProfile::Unigram(std::move(frequencies)),
        /*network_overhead_cost=*/500, /*min_group_size=*/1);
    group1.SetOptimizationCutoffFraction(0.0);
    group1.SetUsePatchMerges(use_patch_merges);

    btree_map<SegmentSet, MergeStrategy> merge_groups = {
        {{0, 1, 2, 3}, group1},
        {{4}, MergeStrategy::None()},
    };
    return segmenter.CodepointToGlyphSegments(roboto.get(), {}, inputs,
                                              merge_groups);
  };

  auto without_pm = run_with_patch_merges(false);
  ASSERT_TRUE(without_pm.ok()) << without_pm.status();
  EXPECT_EQ(without_pm->ToString(),
            R"(initial font: { gid0 }
p0: { gid41, gid648 }
p1: { gid37 }
p2: { gid39 }
p3: { gid117, gid169 }
p4: { gid640 }
p5: { gid700 }
if (s4) then p0
if ((s0 OR s2)) then p1
if ((s1 OR s3)) then p2
if ((s2 OR s3 OR s4)) then p3
if ((s0 OR s2) AND (s2 OR s3 OR s4)) then p4
if ((s1 OR s3) AND (s2 OR s3 OR s4)) then p5
)");

  auto with_pm = run_with_patch_merges(true);
  ASSERT_TRUE(with_pm.ok()) << with_pm.status();
  EXPECT_EQ(with_pm->ToString(),
            R"(initial font: { gid0 }
p0: { gid41, gid648 }
p1: { gid117, gid169 }
p2: { gid37, gid39 }
p3: { gid640, gid700 }
if (s4) then p0
if ((s2 OR s3 OR s4)) then p1
if ((s0 OR s1 OR s2 OR s3)) then p2
if ((s0 OR s1 OR s2 OR s3) AND (s2 OR s3 OR s4)) then p3
)");
}

TEST_F(ClosureGlyphSegmenterTest,
       InitFontMerging_BatchesNonInertLigatureInputsTogether) {
  auto calculator = std::make_shared<MockProbabilityCalculator>(
      std::vector<std::pair<Segment, double>>{
          {{{'a'}}, 0.99},
          {{{'f'}}, 0.65},
          {{{'i'}}, 0.65},
      });
  ProbabilityProfile profile(calculator);
  profile.init_font_merge_threshold = -10.0;
  MergeStrategy strategy = MergeStrategy::CostBased(std::move(profile), 75, 1);

  auto segmentation = CodepointToGlyphSegments(roboto.get(), {},
                                               {{'a'}, {'f'}, {'i'}}, strategy);
  ASSERT_TRUE(segmentation.ok()) << segmentation.status();

  glyph_id_t gid_a = FontHelper::GetNominalGlyph(roboto.get(), 'a').value();
  glyph_id_t gid_f = FontHelper::GetNominalGlyph(roboto.get(), 'f').value();
  glyph_id_t gid_i = FontHelper::GetNominalGlyph(roboto.get(), 'i').value();
  constexpr glyph_id_t gid_fi = 444;
  constexpr glyph_id_t gid_ffi = 446;

  EXPECT_EQ(segmentation->InitialFontSegment().codepoints,
            (CodepointSet{'a', 'f', 'i'}));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_a));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_f));
  EXPECT_TRUE(segmentation->InitialFontGlyphClosure().contains(gid_i));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_fi));
  EXPECT_FALSE(segmentation->InitialFontGlyphClosure().contains(gid_ffi));

  std::vector<SubsetDefinition> expected_segments = {{}, {'f'}, {'i'}};
  EXPECT_EQ(segmentation->Segments(), expected_segments);
  EXPECT_EQ(segmentation->ToString(),
            R"(initial font: { gid0, gid69, gid74, gid77 }
p0: { gid444, gid446 }
if (s1 AND s2) then p0
)");
}

}  // namespace ift::encoder