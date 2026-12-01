#include "ift/encoder/dependency_closure.h"

#include <memory>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "ift/common/bazel_data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"
#include "ift/dep_graph/node.h"
#include "ift/encoder/glyph_closure_cache.h"
#include "ift/encoder/init_subset_defaults.h"
#include "ift/encoder/requested_segmentation_information.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"
#include "tools/cpp/runfiles/runfiles.h"

using absl::btree_set;
using absl::flat_hash_map;
using absl::flat_hash_set;
using absl::Status;
using bazel::tools::cpp::runfiles::Runfiles;
using ift::common::BazelDataFileResolver;
using ift::common::CodepointSet;
using ift::common::DataFileResolver;
using ift::common::FontData;
using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_face_unique_ptr;
using ift::common::make_hb_font;
using ift::common::SegmentSet;
using ift::dep_graph::Node;
using ift::freq::ProbabilityBound;

namespace ift::encoder {

class DependencyClosureTest : public ::testing::Test {
 protected:
  DependencyClosureTest()
      : face(from_file("ift/common/testdata/Roboto-Regular.ttf")),
        double_nested_face(
            from_file("ift/common/testdata/double-nested-components.ttf")),
        noto_sans_jp(from_file("ift/common/testdata/NotoSansJP-Regular.ttf")),
        noto_sans_jp_vf(
            from_file("ift/common/testdata/NotoSansJP-VF.cmap14.ttf")),
        roboto_vf(from_file("ift/common/testdata/Roboto[wdth,wght].ttf")),
        resolver(*BazelDataFileResolver::CreateForTest()),
        closure_cache(*GlyphClosureCache::Create(face.get(), *resolver)),
        segmentation_info(*RequestedSegmentationInformation::Create(
            segments, WithDefaultFeatures(), *closure_cache)),
        dependency_closure(*DependencyClosure::Create(segmentation_info.get(),
                                                      face.get(), *resolver)) {}

  static SubsetDefinition WithDefaultFeatures() {
    SubsetDefinition def;
    AddInitSubsetDefaults(def);
    return def;
  }

  static SubsetDefinition WithDefaultFeatures(CodepointSet codepoints) {
    SubsetDefinition def;
    def.codepoints = codepoints;
    AddInitSubsetDefaults(def);
    return def;
  }

  static hb_face_unique_ptr from_file(const char* filename) {
    auto loader = ift::common::TestFontLoader::Default().value();
    return loader->LoadFace(filename).value();
  }

  std::vector<Segment> segments = {
      /* 0 */ {{'a'}},
      /* 1 */ {{'f'}},
      /* 2 */ {{'i'}},
      /* 3 */ {{'q'}},
      /* 4 */ {{'A'}},
      /* 5 */ {{0xC1 /* Aacute */}},
  };

  void Reconfigure(SubsetDefinition new_init,
                   std::vector<Segment> new_segments) {
    segmentation_info = *RequestedSegmentationInformation::Create(
        new_segments, new_init, *closure_cache);
    dependency_closure = *DependencyClosure::Create(segmentation_info.get(),
                                                    face.get(), *resolver);
  }

  void Reconfigure(hb_face_t* new_face, SubsetDefinition new_init,
                   std::vector<Segment> new_segments) {
    closure_cache = *GlyphClosureCache::Create(new_face, *resolver);
    segmentation_info = *RequestedSegmentationInformation::Create(
        new_segments, new_init, *closure_cache);
    dependency_closure = *DependencyClosure::Create(segmentation_info.get(),
                                                    new_face, *resolver);
  }

  GlyphSet ActivatedGlyphs(const SegmentSet& segments) const {
    GlyphSet out;
    for (const auto& [gid, condition] :
         dependency_closure->AllGlyphConditions()) {
      bool matches = true;
      for (const auto& group : condition.conditions()) {
        if (!group.intersects(segments)) {
          matches = false;
          break;
        }
      }
      if (matches) {
        out.insert(gid);
      }
    }
    return out;
  }

  absl::StatusOr<GlyphSet> ExpectedClosure(const SegmentSet& segments) const {
    GlyphSet gids =
        TRY(closure_cache->SegmentClosure(segmentation_info.get(), segments));
    gids.subtract(segmentation_info->InitFontGlyphs());
    return gids;
  }

  Status CompareAnalysis(SegmentSet segments) {
    SegmentSet other;
    for (segment_index_t i = 0; i < segmentation_info->Segments().size(); ++i) {
      if (!segments.contains(i)) {
        other.insert(i);
      }
    }

    std::string message;
    bool success = true;
    if (!CompareGids("SEGMENTS", ActivatedGlyphs(segments),
                     TRY(ExpectedClosure(segments)), message)) {
      success = false;
    }
    if (!CompareGids("OTHER", ActivatedGlyphs(other),
                     TRY(ExpectedClosure(other)), message)) {
      success = false;
    }

    if (!success) {
      return absl::InvalidArgumentError(message);
    }
    return absl::OkStatus();
  }

  bool CompareGids(absl::string_view name, const GlyphSet& actual,
                   const GlyphSet& expected, std::string& message) {
    std::string op = " == ";
    bool result = true;
    if (actual != expected) {
      op = " != ";
      result = false;
    }

    absl::StrAppend(&message, name, " glyphs: actual ", actual.ToString(), op,
                    "expected ", expected.ToString(), "\n");
    return result;
  }

  hb_face_unique_ptr face;
  hb_face_unique_ptr double_nested_face;
  hb_face_unique_ptr noto_sans_jp;
  hb_face_unique_ptr noto_sans_jp_vf;
  hb_face_unique_ptr roboto_vf;
  std::shared_ptr<DataFileResolver> resolver;
  std::unique_ptr<GlyphClosureCache> closure_cache;
  std::unique_ptr<RequestedSegmentationInformation> segmentation_info;
  std::unique_ptr<DependencyClosure> dependency_closure;
};

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
                  /* 3 */ {{'q'}},
                  /* 4 */ {{'A'}},
                  /* 5 */ {{0xC1 /* Aacute */}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();

  // f (gid 74) is in segment 1
  ASSERT_EQ(conditions.at(74).ToString(), "if (s1) then p0");

  // i (gid 77) is in segment 2
  ASSERT_EQ(conditions.at(77).ToString(), "if (s2) then p0");

  // A (gid 37) is in segment 4, but also needed by Aacute in segment 5
  // so it's s4 OR s5
  ASSERT_EQ(conditions.at(37).ToString(), "if ((s4 OR s5)) then p0");

  // Aacute (gid 117) is in segment 5
  ASSERT_EQ(conditions.at(117).ToString(), "if (s5) then p0");
}

TEST_F(DependencyClosureTest, ExtractAllGlyphInteractingSegments) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'b'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
                  /* 3 */ {{'A'}},
                  /* 4 */ {{0x0391 /* Greek Alpha */}},
              });

  const auto& interacting = dependency_closure->AllGlyphInteractingSegments();

  // .notdef (gid 0) is in init font, so it is not in the result map.
  EXPECT_FALSE(interacting.contains(0));

  // Unitary conditions.
  EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
  EXPECT_EQ(interacting.at(74 /* f */), (SegmentSet{1}));
  EXPECT_EQ(interacting.at(77 /* i */), (SegmentSet{2}));

  // Conjunctive condition ('fi' ligature depends on 'f' AND 'i').
  EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{1, 2}));

  // Disjunctive condition ('A' is also needed by Greek Alpha composite).
  EXPECT_EQ(interacting.at(37 /* A */), (SegmentSet{3, 4}));
  EXPECT_EQ(interacting.at(910 /* Alpha */), (SegmentSet{4}));
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_InitFont) {
  // Move 'f' to init font
  Reconfigure(face.get(), WithDefaultFeatures({'f'}),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'i'}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();

  // 'f' is in init font, so it's not in the result map
  ASSERT_FALSE(conditions.contains(74));

  // i (gid 77) is in segment 1
  ASSERT_EQ(conditions.at(77).ToString(), "if (s1) then p0");
}

TEST_F(DependencyClosureTest, ExtractAllGlyphInteractingSegments_InitFont) {
  // Move 'f' to init font.
  Reconfigure(face.get(), WithDefaultFeatures({'f'}),
              {
                  /* 0 */ {{'b'}},
                  /* 1 */ {{'i'}},
              });

  const auto& interacting = dependency_closure->AllGlyphInteractingSegments();

  // 'f' is in init font, so it's not in the result map.
  EXPECT_FALSE(interacting.contains(74 /* f */));

  EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
  EXPECT_EQ(interacting.at(77 /* i */), (SegmentSet{1}));
  // 'fi' now only depends on 'i' (s1) since 'f' is in the init font.
  EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{1}));
}

TEST_F(DependencyClosureTest, InertSegments) {
  Reconfigure(face.get(), WithDefaultFeatures({}),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'b'}},
                  /* 2 */ {{'f'}},
                  /* 3 */ {{'i'}},
              });

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0, 1}));

  Reconfigure(face.get(), WithDefaultFeatures({}),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'b'}},
                  /* 2 */ {{'f', 'i'}},
              });

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0, 1, 2}));
}

TEST_F(DependencyClosureTest, InertSegments_InitFont) {
  Reconfigure(face.get(), WithDefaultFeatures({'f'}),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'b'}},
                  /* 2 */ {{'i'}},
              });

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0, 1, 2}));
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_Composite) {
  SubsetDefinition aalt;
  aalt.feature_tags.insert(HB_TAG('a', 'a', 'l', 't'));
  SubsetDefinition jp78;
  jp78.feature_tags.insert(HB_TAG('j', 'p', '7', '8'));

  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6717}},
                  /* 1 */ {{0x7891}},
                  /* 2 */ {{0x798f}},
                  /* 3 */ {{0x6406}},
                  /* 4 */ {{0xe0100}},
                  /* 5 */ {{0xfe00}},
                  /* 6 */ {aalt},
                  /* 7 */ {jp78},
              });

  auto conditions = dependency_closure->AllGlyphConditions();

  // g8 is reached via one of two cmap14 entries (U+7891 + U+FE00) or (U+7891 +
  // U+E0100).
  ASSERT_EQ(conditions.at(8).ToString(), "if (s1 AND (s4 OR s5)) then p0");

  // g9 is reached via a single subst of U+6406 which is gated on either
  // aalt or jp78
  ASSERT_EQ(conditions.at(9).ToString(), "if (s3 AND (s6 OR s7)) then p0");
}

TEST_F(DependencyClosureTest, ExtractAllGlyphInteractingSegments_Composite) {
  SubsetDefinition aalt;
  aalt.feature_tags.insert(HB_TAG('a', 'a', 'l', 't'));
  SubsetDefinition jp78;
  jp78.feature_tags.insert(HB_TAG('j', 'p', '7', '8'));

  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6717}},
                  /* 1 */ {{0x7891}},
                  /* 2 */ {{0x798f}},
                  /* 3 */ {{0x6406}},
                  /* 4 */ {{0xe0100}},
                  /* 5 */ {{0xfe00}},
                  /* 6 */ {aalt},
                  /* 7 */ {jp78},
              });

  const auto& interacting = dependency_closure->AllGlyphInteractingSegments();

  EXPECT_EQ(interacting.at(8), (SegmentSet{1, 4, 5}));
  EXPECT_EQ(interacting.at(9), (SegmentSet{3, 6, 7}));
}

TEST_F(DependencyClosureTest,
       ExtractAllGlyphInteractingSegments_Simplification) {
  // U+FB01 maps directly to the 'fi' ligature glyph (gid 444) in cmap, while
  // 'f' (s0) + 'i' (s1) also produces gid 444 via GSUB 'liga'. The condition
  // s0 OR (s0 AND s1) simplifies to s0, masking s1 from TriggeringSegments().
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{'f', 0xFB01 /* fi */}},
                  /* 1 */ {{'i'}},
              });

  EXPECT_EQ(dependency_closure->AllGlyphConditions().at(444).ToString(),
            "if (s0) then p0");
  EXPECT_EQ(dependency_closure->AllGlyphInteractingSegments().at(444),
            (SegmentSet{0, 1}));

  // Contextual substitution in Roboto's 'ccmp' replaces 'i' (s0) with
  // dotlessi (gid 609) when followed by combining marks such as gravecomb (s0)
  // or acutecomb (s1). The CNF edge condition s0 AND (s0 OR s1) simplifies
  // to s0, masking s1 from TriggeringSegments().
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{'i', 0x0300 /* gravecomb */}},
                  /* 1 */ {{0x0301 /* acutecomb */}},
              });

  EXPECT_EQ(dependency_closure->AllGlyphConditions().at(609).ToString(),
            "if (s0) then p0");
  EXPECT_EQ(dependency_closure->AllGlyphInteractingSegments().at(609),
            (SegmentSet{0, 1}));
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_PhaseIsolation) {
  SubsetDefinition ccmp;
  ccmp.feature_tags = {HB_TAG('c', 'c', 'm', 'p')};

  Reconfigure({},
              {
                  /* 0 */ {{0x132 /* IJ */}},
                  /* 1 */ {{0xCD /* Iacute */}},
                  /* 2 */ {{0x301 /* acutecomb */}},
                  /* 3 */ {{ccmp}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();

  // Iacute is reachable via the graph from IJ -glyf-> I -GSUB-> Iacute,
  // but IJ shouldn't be in the conditions as the path requires walking glyf
  // before GSUB edges.
  EXPECT_EQ(conditions.at(652 /* Iacute */).ToString(), "if (s1) then p0");
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_FullFont) {
  CodepointSet unicodes = FontHelper::ToCodepointsSet(face.get());
  btree_set<hb_tag_t> features = FontHelper::GetFeatureTags(face.get());

  std::vector<Segment> segments;
  flat_hash_map<hb_codepoint_t, segment_index_t> cp_to_seg;
  flat_hash_map<hb_tag_t, segment_index_t> layout_to_seg;
  for (hb_codepoint_t cp : unicodes) {
    cp_to_seg[cp] = segments.size();
    segments.push_back({{cp}});
  }
  for (hb_tag_t feature : features) {
    layout_to_seg[feature] = segments.size();
    SubsetDefinition f;
    f.feature_tags.insert(feature);
    segments.push_back({f});
  }

  Reconfigure({}, segments);

  auto conditions = dependency_closure->AllGlyphConditions();

  uint32_t parenleft = cp_to_seg.at('(');
  uint32_t parenright = cp_to_seg.at(')');

  EXPECT_EQ(
      conditions.at(12 /* parenleft */).ToString(),
      // '(' is accesible from either '(' or ')' due to unicode mirroring.
      absl::StrCat("if ((s", parenleft, " OR s", parenright, ")) then p0"));

  // small caps AE is accesible via numerous pathways and forms a complex
  // composite condition (smcp, c2sc, and glyph component substitutions)
  uint32_t AE = cp_to_seg.at(0xC6);
  uint32_t ae = cp_to_seg.at(0xE6);
  uint32_t AEacute = cp_to_seg.at(0x1FC);
  uint32_t aeacute = cp_to_seg.at(0x1FD);
  uint32_t smcp = layout_to_seg.at(HB_TAG('s', 'm', 'c', 'p'));
  uint32_t c2sc = layout_to_seg.at(HB_TAG('c', '2', 's', 'c'));
  EXPECT_EQ(
      conditions.at(627 /* small caps AE */).ToString(),
      absl::StrCat("if ((s", AE, " OR s", ae, " OR s", AEacute, " OR s",
                   aeacute, ") ", "AND (s", AE, " OR s", AEacute, " OR s", smcp,
                   ") ", "AND (s", ae, " OR s", aeacute, " OR s", c2sc, ") ",
                   "AND (s", c2sc, " OR s", smcp, ")) then p0"));
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_PhaseCycle) {
  // This is a case where's there's a cycle in the graph unless you
  // process phase by phase.
  //
  // Cycle: AE -GSUB-> AEacute -glyf-> AE
  SubsetDefinition ccmp;
  ccmp.feature_tags = {HB_TAG('c', 'c', 'm', 'p')};
  Reconfigure({},
              {
                  /* 0 */ {{0xc6 /* AE */}},
                  /* 1 */ {{0x301 /* acutecomb */}},
                  /* 2 */ {{ccmp}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();

  EXPECT_EQ("if (s0) then p0", conditions.at(129 /* AE */).ToString());
  EXPECT_EQ("if (s0 AND s1) then p0",
            conditions.at(117 /* acute */).ToString());
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_BidiCycle) {
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{0x0029 /* ) */}},
                  /* 1 */ {{0x0028 /* ( */}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();

  // GID 11 is '(', GID 12 is ')' in Roboto
  // Both should be reached if either segment is present due to the cycle.
  EXPECT_EQ(conditions.at(12).ToString(), "if ((s0 OR s1)) then p0");
  EXPECT_EQ(conditions.at(13).ToString(), "if ((s0 OR s1)) then p0");
}

TEST_F(DependencyClosureTest, ExtractAllGlyphConditions_UnicodePhasesOrdering) {
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{0xC1 /* Aacute */}},
                  /* 1 */ {{'A'}},
                  /* 2 */ {{0x301 /* acutecomb */}},
              });

  glyph_id_t gid_A = *FontHelper::GetNominalGlyph(face.get(), 'A');
  glyph_id_t gid_Aacute = *FontHelper::GetNominalGlyph(face.get(), 0xC1);

  auto conditions = dependency_closure->AllGlyphConditions();
  EXPECT_EQ(conditions.at(gid_A).ToString(), "if ((s0 OR s1)) then p0");
  EXPECT_EQ(conditions.at(gid_Aacute).ToString(),
            "if ((s0 OR s1) AND (s0 OR s2)) then p0");

  // 0xF901 decomposes to 0x66F4, and (0x66F4, 0xE0101) maps via UVS to glyph
  // 16687. Because Variation Selectors precede Decomposition, s0 (0xF901) does
  // not trigger glyph 16687.
  Reconfigure(noto_sans_jp.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{0xF901}},
                  /* 1 */ {{0xE0101}},
                  /* 2 */ {{0x66F4}},
              });

  conditions = dependency_closure->AllGlyphConditions();
  EXPECT_EQ(conditions.at(16687).ToString(), "if (s1 AND s2) then p0");
}

TEST_F(DependencyClosureTest, Exclusive) {
  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({3});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({0, 3});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, Liga) {
  // Basic liga case split between should be able to be analyzed
  Status s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({2});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1, 2});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1, 2, 3});
  ASSERT_TRUE(s.ok()) << s;

  // One half of the liga is in the init font
  Reconfigure(face.get(), WithDefaultFeatures({'f'}),
              {
                  {{'a'}},
                  {{'i'}},
              });
  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;

  // Should also work when the liga feature is in a segment
  SubsetDefinition liga;
  liga.feature_tags = {HB_TAG('l', 'i', 'g', 'a')};

  Reconfigure({}, {
                      {liga},
                      {{'f'}},
                      {{'i'}},
                  });

  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({2});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({0, 2});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1, 2});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, OverlappingSegments) {
  // One half of the liga is in the init font
  Reconfigure(face.get(), WithDefaultFeatures({}),
              {
                  {{'f'}},
                  {{'i'}},
                  {{'f', 'i'}},
              });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({2});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, UnicodeToGid_ExcludesInitFont) {
  // 0x7528 and 0x2F64 share the same glyph
  Reconfigure(noto_sans_jp.get(), {0x7528},
              {
                  {{0x2F64}},
              });
  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, Disjunctive_Components) {
  // This test font has the graph
  // a -> c -> d
  // b -> c
  //   -> e
  //
  // In this case when analyzing segment 0 (a), d will appear to
  // have no extra incoming edges and with a naive implementation
  // would be classified as exclusive, where it should be disjunctive
  // since it's reachable via segment 1 (through b -> c -> d).
  Reconfigure(double_nested_face.get(), {},
              {
                  {{'a'}},
                  {{'b'}},
              });
  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({0, 1});
  ASSERT_TRUE(s.ok()) << s;

  Reconfigure(double_nested_face.get(), {'a'},
              {
                  {{'b'}},
              });
  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  Reconfigure(double_nested_face.get(), {'b'},
              {
                  {{'a'}},
              });
  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, CodepointNotInFont) {
  Reconfigure(double_nested_face.get(), {},
              {
                  {{'A'}},
              });
  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, SingleSubst) {
  SubsetDefinition c2sc;
  c2sc.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));

  Reconfigure(face.get(), {},
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'b'}},
                  /* 2 */ {{'A'}},
                  /* 3 */ {{0x1FC /* AEacute */}},
                  /* 4 */ {c2sc},
              });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  // c2sc not in init font which A passes through.
  // can still be analyzed in most cases.
  s = CompareAnalysis({2});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({3});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({4});
  ASSERT_TRUE(s.ok()) << s;

  // With c2sc in the init font, we can still analyze the single subst's
  Reconfigure(face.get(), c2sc,
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'b'}},
                  /* 2 */ {{'A'}},
                  /* 3 */ {{0x1FC /* AEacute */}},
              });

  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({2});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({3});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({2, 3});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, Disjunctive) {
  // disable features so those don't create disallowed edges.
  Reconfigure({}, segments);

  // Here 'A' is a component of 'Aacute' so 'A's condition is s4 or s5
  Status s = CompareAnalysis({4});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({5});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, DisjunctivePartialInInitFont) {
  // One half of a disjunctive dep is in the init font.
  Reconfigure({'A'}, {{{0xC1}}});
  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  Reconfigure({0xC1}, {{{'A'}}});
  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, AlreadyInInitFont) {
  // Analysis of something already in the init font is a noop.
  Reconfigure({'A'}, {
                         {{'A'}},
                         {{0xC1}},
                     });
  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, Noop_Features) {
  SubsetDefinition features;
  features.feature_tags.insert(HB_TAG('a', 'b', 'c', 'd'));
  Reconfigure({}, {
                      {{'a'}},
                      {features},
                  });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, UVS) {
  Reconfigure(noto_sans_jp.get(), {},
              {
                  {{0x4fae}},
                  {{0xfe00}},
              });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({0, 1});
  ASSERT_TRUE(s.ok()) << s;

  Reconfigure(noto_sans_jp.get(), {},
              {
                  {{0x4fae, 0xfe00}},
              });
  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  Reconfigure(noto_sans_jp.get(), {0x4fae},
              {
                  {{0xfe00}},
              });
  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  Reconfigure(noto_sans_jp.get(), {0xfe00},
              {
                  {{0x4fae}},
              });
  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, UvsAndFeatures_ConflictingConjunctiveConditions) {
  SubsetDefinition aalt;
  aalt.feature_tags.insert(HB_TAG('a', 'a', 'l', 't'));
  SubsetDefinition jp78;
  jp78.feature_tags.insert(HB_TAG('j', 'p', '7', '8'));

  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6717}},
                  /* 1 */ {{0x7891}},
                  /* 2 */ {{0x798f}},
                  /* 3 */ {{0x6406}},
                  /* 4 */ {{0xe0100}},
                  /* 5 */ {{0xfe00}},
                  /* 6 */ {aalt},
                  /* 7 */ {jp78},
              });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({2});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({3});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({4});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({5});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({6});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({7});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, BidiMirroring) {
  // Test that the dep graph analysis accounts for bidi mirroring in the
  // harfbuzz closure
  Reconfigure({}, {
                      {{0x2264 /* less equal */}},
                      {{0x2265 /* greater equal */}},
                  });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, SegmentsChanged) {
  // Test that the dep graph analysis accounts for bidi mirroring in the
  // harfbuzz closure
  Reconfigure({}, {
                      {{'a'}},
                      {{'b'}},
                  });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;

  s = segmentation_info->ReassignInitSubset(*closure_cache, {'a'});
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, SegmentsMerged_GlyphConditionsUpdate) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();
  ASSERT_EQ(conditions.at(69 /* a */).ToString(), "if (s0) then p0");
  ASSERT_EQ(conditions.at(74 /* f */).ToString(), "if (s1) then p0");
  ASSERT_EQ(conditions.at(77 /* i */).ToString(), "if (s2) then p0");
  ASSERT_EQ(conditions.at(444 /* fi */).ToString(), "if (s1 AND s2) then p0");

  Status s = dependency_closure->SegmentsMerged(2, {1, 2});
  ASSERT_TRUE(s.ok()) << s;

  conditions = dependency_closure->AllGlyphConditions();

  EXPECT_EQ(conditions.at(69).ToString(), "if (s0) then p0");
  EXPECT_EQ(conditions.at(74).ToString(), "if (s2) then p0");
  EXPECT_EQ(conditions.at(77).ToString(), "if (s2) then p0");
  EXPECT_EQ(conditions.at(444).ToString(), "if (s2) then p0");
}

TEST_F(DependencyClosureTest,
       SegmentsMerged_GlyphInteractingSegmentsUpdate) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'b'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
                  /* 3 */ {{'A'}},
                  /* 4 */ {{0x0391 /* Greek Alpha */}},
              });

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    ASSERT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
    ASSERT_EQ(interacting.at(74 /* f */), (SegmentSet{1}));
    ASSERT_EQ(interacting.at(77 /* i */), (SegmentSet{2}));
    ASSERT_EQ(interacting.at(444 /* fi */), (SegmentSet{1, 2}));
    ASSERT_EQ(interacting.at(37 /* A */), (SegmentSet{3, 4}));
    ASSERT_EQ(interacting.at(910 /* Alpha */), (SegmentSet{4}));
  }

  // Merge {1, 2} into 2.
  segmentation_info->AssignMergedSegment(2, {1}, Segment(SubsetDefinition{'f', 'i'}));
  Status s = dependency_closure->SegmentsMerged(2, {1, 2});
  ASSERT_TRUE(s.ok()) << s;

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
    EXPECT_EQ(interacting.at(74 /* f */), (SegmentSet{2}));
    EXPECT_EQ(interacting.at(77 /* i */), (SegmentSet{2}));
    EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{2}));
    EXPECT_EQ(interacting.at(37 /* A */), (SegmentSet{3, 4}));
    EXPECT_EQ(interacting.at(910 /* Alpha */), (SegmentSet{4}));
  }

  // Partial merge of a multi-segment disjunctive set {3, 4}: merge {0, 3} -> 0.
  segmentation_info->AssignMergedSegment(0, {3}, Segment(SubsetDefinition{'b', 'A'}));
  s = dependency_closure->SegmentsMerged(0, {0, 3});
  ASSERT_TRUE(s.ok()) << s;

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
    EXPECT_EQ(interacting.at(37 /* A */), (SegmentSet{0, 4}));
    EXPECT_EQ(interacting.at(910 /* Alpha */), (SegmentSet{4}));
    EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{2}));
  }
}

TEST_F(DependencyClosureTest,
       SegmentsMerged_ChainedAfterConditionSimplification) {
  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6717}},
                  /* 1 */ {{0x7891}},
                  /* 2 */ {{0x798f}},
                  /* 3 */ {{0xe0100}},
                  /* 4 */ {{0xfe00}},
              });

  ASSERT_EQ(dependency_closure->AllGlyphConditions().at(8).ToString(),
            "if (s1 AND (s3 OR s4)) then p0");
  ASSERT_EQ(dependency_closure->AllGlyphInteractingSegments().at(8),
            (SegmentSet{1, 3, 4}));

  // Merging {1, 3} into 1 simplifies g8's activation condition to "if (s1)" via
  // s1 AND (s1 OR s4), but s4 still interacts with g8.
  segmentation_info->AssignMergedSegment(
      1, {3}, Segment(SubsetDefinition{0x7891, 0xe0100}));
  Status s = dependency_closure->SegmentsMerged(1, {1, 3});
  ASSERT_TRUE(s.ok()) << s;

  EXPECT_EQ(dependency_closure->AllGlyphConditions().at(8).ToString(),
            "if (s1) then p0");
  EXPECT_EQ(dependency_closure->AllGlyphInteractingSegments().at(8),
            (SegmentSet{1, 4}));

  // Subsequent merge of {2, 4} into 2 must still update g8's interacting
  // segments even though s4 is no longer in TriggeringSegments().
  segmentation_info->AssignMergedSegment(
      2, {4}, Segment(SubsetDefinition{0x798f, 0xfe00}));
  s = dependency_closure->SegmentsMerged(2, {2, 4});
  ASSERT_TRUE(s.ok()) << s;

  EXPECT_EQ(dependency_closure->AllGlyphInteractingSegments().at(8),
            (SegmentSet{1, 2}));
}

TEST_F(DependencyClosureTest,
       SegmentsMerged_NonDisjoint_GlyphInteractingSegmentsUpdate) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'f'}},
                  /* 1 */ {{'i'}},
                  /* 2 */ {{'f', 'i'}},
              });

  ASSERT_FALSE(segmentation_info->SegmentsAreDisjoint());
  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    ASSERT_EQ(interacting.at(74 /* f */), (SegmentSet{0, 2}));
    ASSERT_EQ(interacting.at(77 /* i */), (SegmentSet{1, 2}));
    ASSERT_EQ(interacting.at(444 /* fi */), (SegmentSet{0, 1, 2}));
  }

  segmentation_info->AssignMergedSegment(1, {0},
                                         Segment(SubsetDefinition{'f', 'i'}));
  Status s = dependency_closure->SegmentsMerged(1, {0, 1});
  ASSERT_TRUE(s.ok()) << s;

  const auto& interacting = dependency_closure->AllGlyphInteractingSegments();
  EXPECT_EQ(interacting.at(74 /* f */), (SegmentSet{1, 2}));
  EXPECT_EQ(interacting.at(77 /* i */), (SegmentSet{1, 2}));
  EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{1, 2}));
}

TEST_F(DependencyClosureTest, SegmentsMerged_InertSegments) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
              });

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0}));

  Status s = dependency_closure->SegmentsMerged(2, {1, 2});
  ASSERT_TRUE(s.ok()) << s;

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0, 2}));
}

TEST_F(DependencyClosureTest, InitFontChanged_GlyphConditionsUpdate) {
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
              });

  auto conditions = dependency_closure->AllGlyphConditions();
  ASSERT_TRUE(conditions.contains(74 /* f */));

  Status s = segmentation_info->ReassignInitSubset(*closure_cache,
                                                   WithDefaultFeatures({'f'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  conditions = dependency_closure->AllGlyphConditions();
  // 'f' should no longer be in conditions
  EXPECT_FALSE(conditions.contains(74 /* f */));
  // 'fi' should now only depend on 'i' (s2)
  EXPECT_EQ(conditions.at(444 /* fi */).ToString(), "if (s2) then p0");
}

TEST_F(DependencyClosureTest, InitFontChanged_GlyphInteractingSegmentsUpdate) {
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{'b'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
              });

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    ASSERT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
    ASSERT_EQ(interacting.at(74 /* f */), (SegmentSet{1}));
    ASSERT_EQ(interacting.at(77 /* i */), (SegmentSet{2}));
    ASSERT_EQ(interacting.at(444 /* fi */), (SegmentSet{1, 2}));
  }

  Status s = segmentation_info->ReassignInitSubset(*closure_cache,
                                                   WithDefaultFeatures({'f'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged({1});
  ASSERT_TRUE(s.ok()) << s;

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    EXPECT_FALSE(interacting.contains(74 /* f */));
    EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{2}));
    EXPECT_EQ(interacting.at(77 /* i */), (SegmentSet{2}));
    EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
  }

  s = segmentation_info->ReassignInitSubset(*closure_cache,
                                            WithDefaultFeatures({'f', 'i'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged({2});
  ASSERT_TRUE(s.ok()) << s;

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    EXPECT_FALSE(interacting.contains(74 /* f */));
    EXPECT_FALSE(interacting.contains(77 /* i */));
    EXPECT_FALSE(interacting.contains(444 /* fi */));
    EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{0}));
  }
}

TEST_F(DependencyClosureTest, SegmentsReset_GlyphInteractingSegmentsUpdate) {
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{'b'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
                  /* 3 */ {{'A'}},
                  /* 4 */ {{0x0391 /* Greek Alpha */}},
              });

  {
    const auto& interacting =
        dependency_closure->AllGlyphInteractingSegments();
    ASSERT_EQ(interacting.at(444 /* fi */), (SegmentSet{1, 2}));
    ASSERT_EQ(interacting.at(37 /* A */), (SegmentSet{3, 4}));
  }

  segmentation_info->ResetSegments({
      /* 0 */ {{'f', 'i'}},
      /* 1 */ {{0x0391 /* Greek Alpha */}},
      /* 2 */ {{'b'}},
      /* 3 */ {{'A'}},
  });
  Status s = dependency_closure->SegmentsReset();
  ASSERT_TRUE(s.ok()) << s;

  const auto& interacting = dependency_closure->AllGlyphInteractingSegments();
  EXPECT_EQ(interacting.at(74 /* f */), (SegmentSet{0}));
  EXPECT_EQ(interacting.at(77 /* i */), (SegmentSet{0}));
  EXPECT_EQ(interacting.at(444 /* fi */), (SegmentSet{0}));
  EXPECT_EQ(interacting.at(910 /* Alpha */), (SegmentSet{1}));
  EXPECT_EQ(interacting.at(70 /* b */), (SegmentSet{2}));
  EXPECT_EQ(interacting.at(37 /* A */), (SegmentSet{1, 3}));
}

TEST_F(DependencyClosureTest, InitFontChanged_InertSegments) {
  Reconfigure(face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
              });

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0}));

  Status s = segmentation_info->ReassignInitSubset(*closure_cache,
                                                   WithDefaultFeatures({'f'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  ASSERT_EQ(dependency_closure->InertSegments(), (SegmentSet{0, 2}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith_Nodes) {
  SubsetDefinition aalt;
  aalt.feature_tags.insert(HB_TAG('a', 'a', 'l', 't'));
  SubsetDefinition jp78;
  jp78.feature_tags.insert(HB_TAG('j', 'p', '7', '8'));
  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6717}},
                  /* 1 */ {{0x7891}},
                  /* 2 */ {{0x798f}},
                  /* 3 */ {{0x6406}},
                  /* 4 */ {{0xe0100}},
                  /* 5 */ {{0xfe00}},
                  /* 6 */ {aalt},
                  /* 7 */ {jp78},
              });

  auto s =
      dependency_closure->SegmentsThatInteractWith({Node::Unicode(0x6717)});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{0, 4, 5}));

  s = dependency_closure->SegmentsThatInteractWith(
      {Node::Glyph(6 /* U+6717 UVS alt */)});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{0, 4, 5}));

  s = dependency_closure->SegmentsThatInteractWith(
      {Node::Unicode(0x798f), Node::Feature(HB_TAG('j', 'p', '7', '8'))});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2, 3, 5, 6, 7}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith_SubsetDef) {
  SubsetDefinition aalt;
  aalt.feature_tags.insert(HB_TAG('a', 'a', 'l', 't'));

  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6406}},
                  /* 1 */ {{0x640f}},
                  /* 2 */ {aalt},
              });

  SubsetDefinition query_def;
  query_def.codepoints = {0x6406};
  query_def.feature_tags = {HB_TAG('a', 'a', 'l', 't')};

  auto s = dependency_closure->SegmentsThatInteractWith(query_def);
  ASSERT_TRUE(s.ok()) << s.status();
  // Since aalt is in the input 640f is reached from it and thus s1
  // is in the interaction group.
  ASSERT_EQ(*s, (SegmentSet{0, 1, 2}));

  query_def.codepoints = {0x640f};
  query_def.feature_tags = {};
  s = dependency_closure->SegmentsThatInteractWith(query_def);
  ASSERT_TRUE(s.ok()) << s.status();
  // without aalt, s0 isn't interacting since 640f doesn't interact with 6406
  ASSERT_EQ(*s, (SegmentSet{1, 2}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith) {
  Reconfigure(WithDefaultFeatures(), {
                                         {{'a'}},
                                         {{'b'}},
                                         {{'f'}},
                                         {{'i'}},
                                     });

  auto s = dependency_closure->SegmentsThatInteractWith(GlyphSet{69 /* a */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{0}));

  s = dependency_closure->SegmentsThatInteractWith(GlyphSet{70 /* b */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{1}));

  s = dependency_closure->SegmentsThatInteractWith(GlyphSet{69, 70});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{0, 1}));

  s = dependency_closure->SegmentsThatInteractWith(GlyphSet{74 /* f */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2, 3}));

  s = dependency_closure->SegmentsThatInteractWith(GlyphSet{444});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2, 3}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith_Context) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'x'}},
                  /* 1 */ {{'q'}},
                  /* 2 */ {{'i'}},
                  /* 3 */ {{0x300 /* gravecomb */}},
              });

  ASSERT_EQ(segmentation_info->FullClosure(),
            (GlyphSet{0, 68, 77, 85, 92, 141, 168, 609, 678}));

  auto s = dependency_closure->SegmentsThatInteractWith(
      GlyphSet{609 /* dotlessi */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2, 3}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith_FeaturesInContext) {
  SubsetDefinition ccmp;
  ccmp.feature_tags = {HB_TAG('c', 'c', 'm', 'p')};
  Reconfigure({}, {
                      {{'x'}},
                      {{'q'}},
                      {{'i'}},
                      {{0x300 /* gravecomb */}},
                      {{ccmp}},
                  });

  ASSERT_EQ(segmentation_info->FullClosure(),
            (GlyphSet{0, 68, 77, 85, 92, 141, 168, 609, 678}));

  auto s = dependency_closure->SegmentsThatInteractWith(
      GlyphSet{609 /* dotlessi */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2, 3, 4}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith_InitFontContext) {
  Reconfigure(WithDefaultFeatures({'i'}),
              {
                  {{'x'}},
                  {{'q'}},
                  {{0x300 /* gravecomb */}},
              });

  ASSERT_EQ(segmentation_info->FullClosure(),
            (GlyphSet{0, 68, 77, 85, 92, 141, 168, 609, 678}));

  auto s = dependency_closure->SegmentsThatInteractWith(
      GlyphSet{609 /* dotlessi */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2}));
}

TEST_F(DependencyClosureTest,
       SegmentsThatInteractWith_FeaturesAndInitFontContext) {
  SubsetDefinition ccmp;
  ccmp.feature_tags = {HB_TAG('c', 'c', 'm', 'p')};
  Reconfigure({'i'}, {
                         {{'x'}},
                         {{'q'}},
                         {{0x300 /* gravecomb */}},
                         {ccmp},
                     });

  ASSERT_EQ(segmentation_info->FullClosure(),
            (GlyphSet{0, 68, 77, 85, 92, 141, 168, 609, 678}));

  auto s = dependency_closure->SegmentsThatInteractWith(
      GlyphSet{609 /* dotlessi */});
  ASSERT_TRUE(s.ok()) << s.status();
  ASSERT_EQ(*s, (SegmentSet{2, 3}));
}

TEST_F(DependencyClosureTest, SegmentsThatInteractWith_LayoutFeatures) {
  SubsetDefinition aalt;
  aalt.feature_tags.insert(HB_TAG('a', 'a', 'l', 't'));
  SubsetDefinition jp78;
  jp78.feature_tags.insert(HB_TAG('j', 'p', '7', '8'));
  Reconfigure(noto_sans_jp_vf.get(), {},
              {
                  /* 0 */ {{0x6406}},
                  /* 1 */ {{0x640f}},
                  /* 2 */ {aalt},
                  /* 3 */ {jp78},
              });

  auto s =
      dependency_closure->SegmentsThatInteractWith(GlyphSet{1 /* U+6406 */});
  ASSERT_TRUE(s.ok()) << s.status();
  // The key result here is that for s1 isn't considered to be in the
  // interaction group despite both interacting with s2 and s3 (likewise for
  // s0).
  ASSERT_EQ(*s, (SegmentSet{0, 2, 3}));

  s = dependency_closure->SegmentsThatInteractWith(
      GlyphSet{9 /* single sub of U+6406 */});
  ASSERT_TRUE(s.ok()) << s.status();
  // The key result here is that for s1 isn't considered to be in the
  // interaction group despite both interacting with s2 and s3 (likewise for
  // s0).
  ASSERT_EQ(*s, (SegmentSet{0, 2, 3}));
}

TEST_F(DependencyClosureTest, InitFontFeatureConjunction) {
  SubsetDefinition init;
  init.codepoints = {0x30}; /* zero */
  init.gids = {20};

  SubsetDefinition s0{8320};
  SubsetDefinition s1{};
  s1.feature_tags.insert(HB_TAG('s', 'u', 'b', 's'));

  Reconfigure(roboto_vf.get(), init,
              {
                  /* 0 */ {s0},
                  /* 1 */ {s1},
              });

  Status s = CompareAnalysis({0});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({1});
  ASSERT_TRUE(s.ok()) << s;

  s = CompareAnalysis({0, 1});
  ASSERT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, SegmentsToAffected) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
                  /* 3 */ {{'q'}},
                  /* 4 */ {{'A'}},
                  /* 5 */ {{0xC1 /* Aacute */}},
              });

  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({0}),
            (GlyphSet{69 /* a */, 667 /* aacute */}));
  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({1}),
            (GlyphSet{74 /* f */, 444 /* fi */, 446 /* ffi */}));
  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({2}),
            (GlyphSet{77 /* i */, 141 /* dotlessi */, 444 /* fi */,
                      446 /* ffi */, 609 /* dotlessi */, 679 /* iacute */}));
  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({4}),
            (GlyphSet{37 /* A */}));
  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({5}),
            (GlyphSet{
                37 /* A */,
                117 /* acute */,
                141, /* dotlessi */
                169, /* acutecomb */
                609, /* dotlessi */
                640 /* Aacute */,
                667, /* aacute */
                679, /* iacute */
            }));

  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({1, 2}),
            (GlyphSet{74, 77, 141, 444, 446, 609, 679}));

  auto nodes = dependency_closure->SegmentsToAffectedNodeConditions({1});
  EXPECT_EQ(nodes, (flat_hash_set<Node>{Node::Segment(1), Node::Unicode('f'),
                                        Node::Glyph(74), Node::Glyph(444),
                                        Node::Glyph(446)}));
}

TEST_F(DependencyClosureTest, InitFontChanged_Caching) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'f'}},
                  /* 2 */ {{'i'}},
              });

  auto conditions1 = dependency_closure->AllGlyphConditions();
  ASSERT_EQ(conditions1.at(74 /* f */).ToString(), "if (s1) then p0");

  // Change init font to include 'f'
  Status s = segmentation_info->ReassignInitSubset(*closure_cache,
                                                   WithDefaultFeatures({'f'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  auto conditions2 = dependency_closure->AllGlyphConditions();
  // 'f' should now be in init font, so not in conditions
  ASSERT_FALSE(conditions2.contains(74 /* f */));
  ASSERT_EQ(conditions2.at(77 /* i */).ToString(), "if (s2) then p0");

  // Change init font again to add 'i'
  s = segmentation_info->ReassignInitSubset(*closure_cache,
                                            WithDefaultFeatures({'f', 'i'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  auto conditions3 = dependency_closure->AllGlyphConditions();
  ASSERT_FALSE(conditions3.contains(74 /* f */));
  ASSERT_FALSE(conditions3.contains(77 /* i */));
  ASSERT_FALSE(conditions3.contains(
      444 /* fi */));  // now that f, i are in init font so should fi
  ASSERT_EQ(conditions3.at(69 /* a */).ToString(), "if (s0) then p0");
}

TEST_F(DependencyClosureTest, InitFontChanged_PreservesBidiEdges) {
  Reconfigure(WithDefaultFeatures(),
              {
                  /* 0 */ {{'a'}},
                  /* 1 */ {{'('}},
                  /* 2 */ {{')'}},
              });

  auto conditions1 = dependency_closure->AllGlyphConditions();
  ASSERT_EQ(conditions1.at(69 /* a */).ToString(), "if (s0) then p0");
  ASSERT_EQ(conditions1.at(12 /* ( */).ToString(), "if ((s1 OR s2)) then p0");
  ASSERT_EQ(conditions1.at(13 /* ) */).ToString(), "if ((s1 OR s2)) then p0");

  // Change init font to include 'a' (partial update on Init phase must
  // preserve bidi edges between '(' and ')').
  Status s = segmentation_info->ReassignInitSubset(*closure_cache,
                                                   WithDefaultFeatures({'a'}));
  ASSERT_TRUE(s.ok()) << s;

  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  auto conditions2 = dependency_closure->AllGlyphConditions();
  ASSERT_FALSE(conditions2.contains(69 /* a */));
  EXPECT_EQ(conditions2.at(12 /* ( */).ToString(), "if ((s1 OR s2)) then p0");
  EXPECT_EQ(conditions2.at(13 /* ) */).ToString(), "if ((s1 OR s2)) then p0");
}

TEST_F(DependencyClosureTest, AlwaysTrueGlyphs_NestedContextOverApproximation) {
  hb_face_unique_ptr nested_face =
      from_file("ift/common/testdata/Roboto-Regular.nested-context.ttf");
  Reconfigure(nested_face.get(), WithDefaultFeatures({'a', 'b'}), {{{'c'}}});

  // Lookup 0 ('c', 'a' -> Lookup 1) -> Lookup 1 ('a', 'b' -> Lookup 2) ->
  // Lookup 2 ('a' -> gid 4) drops the outer 'c' requirement in
  // hb_subset_depend (FROM_NESTED_CONTEXT), so dep-graph closure evaluates gid
  // 4 as always true while hb-subset keeps gid 4 out of InitFontGlyphs().
  EXPECT_TRUE(segmentation_info->FullClosure().contains(4));
  EXPECT_FALSE(segmentation_info->InitFontGlyphs().contains(4));
  EXPECT_EQ(dependency_closure->AlwaysTrueGlyphs(), (GlyphSet{4}));
  EXPECT_TRUE(dependency_closure->AllGlyphConditions().at(4).IsAlwaysTrue());
}

TEST_F(DependencyClosureTest, PostGsubMathClosure) {
  hb_face_unique_ptr math_face =
      from_file("ift/common/testdata/NotoSansMath-Regular.subset.ttf");
  Reconfigure(math_face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{0x222B}},  // uni222B
                  /* 1 */ {{0x2044}},  // fraction
              });

  // uni222B (17) -> GSUB rtlm -> uni222B.rtlm (19) -> MATH variant ->
  // uni222B.rtlm.s01 (29).
  ASSERT_TRUE(segmentation_info->FullClosure().contains(29));
  auto conditions = dependency_closure->AllGlyphConditions();
  for (glyph_id_t gid : segmentation_info->FullClosure()) {
    if (!segmentation_info->InitFontGlyphs().contains(gid)) {
      EXPECT_TRUE(conditions.contains(gid)) << "missing gid " << gid;
    }
  }
  EXPECT_EQ(conditions.at(19 /* uni222B.rtlm */).ToString(), "if (s0) then p0");
  EXPECT_EQ(conditions.at(29 /* uni222B.rtlm.s01 */).ToString(),
            "if (s0) then p0");

  Status s = CompareAnalysis({0});
  EXPECT_TRUE(s.ok()) << s;
  s = CompareAnalysis({1});
  EXPECT_TRUE(s.ok()) << s;

  // Move uni222B into the init font and verify post-GSUB MATH glyphs move into
  // the init font cleanly during incremental InitFontChanged updates.
  s = segmentation_info->ReassignInitSubset(*closure_cache,
                                            WithDefaultFeatures({0x222B}));
  ASSERT_TRUE(s.ok()) << s;
  s = dependency_closure->InitFontChanged(SegmentSet::all());
  ASSERT_TRUE(s.ok()) << s;

  auto updated = dependency_closure->AllGlyphConditions();
  EXPECT_FALSE(updated.contains(17 /* uni222B */));
  EXPECT_FALSE(updated.contains(19 /* uni222B.rtlm */));
  EXPECT_FALSE(updated.contains(29 /* uni222B.rtlm.s01 */));
  s = CompareAnalysis({1});
  EXPECT_TRUE(s.ok()) << s;
}

TEST_F(DependencyClosureTest, ChainContextFormat2SharedRuleDifferentLookahead) {
  hb_face_unique_ptr sogdian_face =
      from_file("ift/common/testdata/NotoSansSogdian-Regular.subset.ttf");
  Reconfigure(sogdian_face.get(), WithDefaultFeatures(),
              {
                  /* 0 */ {{0x10F30}},  // AlephSep
                  /* 1 */ {{0x10F3A}},  // MemSep
                  /* 2 */ {{0x10F42}},  // TawSep
              });

  // Lookups 9 and 11 share deduplicated Coverage, InputClassDef, RuleSet, and
  // Rule tables and differ only in LookAheadClassDef (Aleph vs Taw). Without
  // keying HarfBuzz's depend context_set_cache on backtrack/lookahead class
  // defs, activating Mem + Taw misses the Taw context edges for MemIni.L (19)
  // and MemMed.L (20).
  for (const SegmentSet& segs :
       {SegmentSet{0}, SegmentSet{1}, SegmentSet{2}, SegmentSet{0, 1},
        SegmentSet{1, 2}, SegmentSet{0, 2}}) {
    Status s = CompareAnalysis(segs);
    EXPECT_TRUE(s.ok()) << "segments " << segs.ToString() << ": " << s;
  }

  GlyphSet mem_only = ActivatedGlyphs({1});
  EXPECT_FALSE(mem_only.contains(19 /* MemIni.L */));
  EXPECT_FALSE(mem_only.contains(20 /* MemMed.L */));

  GlyphSet mem_and_aleph = ActivatedGlyphs({0, 1});
  EXPECT_TRUE(mem_and_aleph.contains(19 /* MemIni.L */));
  EXPECT_TRUE(mem_and_aleph.contains(20 /* MemMed.L */));

  GlyphSet mem_and_taw = ActivatedGlyphs({1, 2});
  EXPECT_TRUE(mem_and_taw.contains(19 /* MemIni.L */));
  EXPECT_TRUE(mem_and_taw.contains(20 /* MemMed.L */));
}

TEST_F(DependencyClosureTest, ReleaseInitFontCaches_SegmentsMergedWorks) {
  Reconfigure(WithDefaultFeatures(), {
                                         /* 0 */ {{'a'}},
                                         /* 1 */ {{'f'}},
                                         /* 2 */ {{'i'}},
                                     });

  dependency_closure->ReleaseInitFontCaches();

  segmentation_info->AssignMergedSegment(1, {2}, Segment{{'f', 'i'}});
  Status s = dependency_closure->SegmentsMerged(1, {1, 2});
  ASSERT_TRUE(s.ok()) << s;

  auto expected =
      DependencyClosure::Create(segmentation_info.get(), face.get(), *resolver);
  ASSERT_TRUE(expected.ok()) << expected.status();

  EXPECT_EQ(dependency_closure->AllGlyphConditions(),
            (*expected)->AllGlyphConditions());
  EXPECT_EQ(dependency_closure->AllGlyphInteractingSegments(),
            (*expected)->AllGlyphInteractingSegments());
  EXPECT_EQ(dependency_closure->InertSegments(), (*expected)->InertSegments());
  EXPECT_EQ(dependency_closure->SegmentsToAffectedGlyphs({1}),
            (*expected)->SegmentsToAffectedGlyphs({1}));
}

TEST_F(DependencyClosureTest,
       ReleaseInitFontCaches_FailsOnInitCacheOperations) {
  Reconfigure(WithDefaultFeatures(), {
                                         /* 0 */ {{'a'}},
                                         /* 1 */ {{'f'}},
                                         /* 2 */ {{'i'}},
                                     });

  dependency_closure->ReleaseInitFontCaches();

  EXPECT_TRUE(
      absl::IsFailedPrecondition(dependency_closure->InitFontChanged({1})));
  EXPECT_TRUE(absl::IsFailedPrecondition(dependency_closure->SegmentsReset()));

  // Non-disjoint SegmentsMerged delegates to InitFontChanged and also fails.
  Reconfigure(WithDefaultFeatures(), {
                                         /* 0 */ {{'a', 'b'}},
                                         /* 1 */ {{'b', 'c'}},
                                     });
  dependency_closure->ReleaseInitFontCaches();
  EXPECT_TRUE(absl::IsFailedPrecondition(
      dependency_closure->SegmentsMerged(0, {0, 1})));
}

TEST_F(DependencyClosureTest, CreateImmutable) {
  auto verify_equivalence = [&](hb_face_t* test_face,
                                std::vector<Segment> test_segments) {
    auto cache = *GlyphClosureCache::Create(test_face, *resolver);
    auto info_mutable = *RequestedSegmentationInformation::Create(
        test_segments, WithDefaultFeatures(), *cache);
    auto info_immutable = *RequestedSegmentationInformation::Create(
        test_segments, WithDefaultFeatures(), *cache);

    auto mutable_closure =
        *DependencyClosure::Create(info_mutable.get(), test_face, *resolver);
    auto immutable_closure = *DependencyClosure::CreateImmutable(
        info_immutable.get(), test_face, *resolver);

    EXPECT_EQ(immutable_closure->AllGlyphConditions(),
              mutable_closure->AllGlyphConditions());
    EXPECT_EQ(immutable_closure->AllGlyphInteractingSegments(),
              mutable_closure->AllGlyphInteractingSegments());
    EXPECT_EQ(immutable_closure->AlwaysTrueGlyphs(),
              mutable_closure->AlwaysTrueGlyphs());
    EXPECT_EQ(immutable_closure->InertSegments(),
              mutable_closure->InertSegments());

    EXPECT_TRUE(absl::IsFailedPrecondition(
        immutable_closure->InitFontChanged(SegmentSet::all())));
    EXPECT_TRUE(absl::IsFailedPrecondition(immutable_closure->SegmentsReset()));
    EXPECT_TRUE(absl::IsFailedPrecondition(
        immutable_closure->SegmentsMerged(0, {0, 1})));
  };

  verify_equivalence(face.get(), {
                                     /* 0 */ {{'a'}},
                                     /* 1 */ {{'f'}},
                                     /* 2 */ {{'i'}},
                                     /* 3 */ {{'('}},
                                     /* 4 */ {{')'}},
                                 });

  hb_face_unique_ptr math_face =
      from_file("ift/common/testdata/NotoSansMath-Regular.subset.ttf");
  verify_equivalence(math_face.get(), {
                                          /* 0 */ {{0x222B}},  // uni222B
                                          /* 1 */ {{0x2044}},  // fraction
                                      });
}

}  // namespace ift::encoder

// TODO(garretrieger): missing tests
// - CFF seac test.
// - COLRv1 font tests.

// TODO(garretrieger) more tests (once functionality is available):
// - partial invalidation tests including w/ "accurate" indices.
// - Test case with a feature segment + otherwise disjunctive GSUB (eg. smcp
// single sub)
// - case where init font makes a conjunctive thing exclusive (eg. UVS and/or
// liga).
// - liga
// - UVS, including when mixed with init font.
