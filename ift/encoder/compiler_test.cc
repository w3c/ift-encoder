#include "ift/encoder/compiler.h"

#include <stdlib.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "gtest/gtest.h"
#include "hb-ot.h"
#include "ift/client/fontations_client.h"
#include "ift/common/axis_range.h"
#include "ift/common/binary_patch.h"
#include "ift/common/brotli_binary_patch.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/subsetter_settings.h"
#include "ift/proto/ift_table.h"
#include "ift/proto/patch_encoding.h"
#include "ift/proto/patch_map.h"
#include "ift/testdata/test_segments.h"

using absl::btree_map;
using absl::btree_set;
using absl::flat_hash_map;
using absl::Span;
using absl::Status;
using absl::StatusOr;
using absl::StrCat;
using absl::string_view;
using ift::client::ToGraph;
using ift::common::AxisRange;
using ift::common::BinaryPatch;
using ift::common::BrotliBinaryPatch;
using ift::common::CodepointSet;
using ift::common::FontData;
using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_face_unique_ptr;
using ift::common::IntSet;
using ift::common::make_hb_set;
using ift::proto::DEFAULT_ENCODING;
using ift::proto::GLYPH_KEYED;
using ift::proto::IFTTable;
using ift::proto::PatchEncoding;
using ift::proto::PatchMap;
using ift::proto::TABLE_KEYED_FULL;
using ift::proto::TABLE_KEYED_PARTIAL;
using ift::testdata::TestSegment1;
using ift::testdata::TestSegment2;
using ift::testdata::TestSegment3;
using ift::testdata::TestSegment4;

namespace ift::encoder {

typedef btree_map<std::string, btree_set<std::string>> graph;
constexpr hb_tag_t kWght = HB_TAG('w', 'g', 'h', 't');
constexpr hb_tag_t kWdth = HB_TAG('w', 'd', 't', 'h');

class CompilerTest : public ::testing::Test {
 protected:
  CompilerTest() {
    loader = ift::common::TestFontLoader::Default().value();
    font = from_file("ift/common/testdata/Roboto-Regular.abcd.ttf");
    full_font = from_file("ift/common/testdata/Roboto-Regular.ttf");
    woff2_font = from_file("ift/common/testdata/Roboto-Regular.abcd.woff2");
    vf_font = from_file("ift/common/testdata/Roboto[wdth,wght].ttf");
    noto_sans_jp =
        from_file("ift/common/testdata/NotoSansJP-Regular.subset.ttf");

    auto face = noto_sans_jp.face();
    GlyphSet init;
    init.insert_range(0, hb_face_get_glyph_count(face.get()) - 1);

    GlyphSet excluded;
    excluded.insert_sorted_array(testdata::TEST_SEGMENT_1);
    excluded.insert_sorted_array(testdata::TEST_SEGMENT_2);
    excluded.insert_sorted_array(testdata::TEST_SEGMENT_3);
    excluded.insert_sorted_array(testdata::TEST_SEGMENT_4);

    init.subtract(excluded);

    segment_0_gids = init;
    segment_1_gids = TestSegment1();
    segment_2_gids = TestSegment2();
    segment_3_gids = TestSegment3();
    segment_4_gids = TestSegment4();

    segment_0_cps = FontHelper::GidsToUnicodes(face.get(), segment_0_gids);
    segment_1_cps = FontHelper::GidsToUnicodes(face.get(), segment_1_gids);
    segment_2_cps = FontHelper::GidsToUnicodes(face.get(), segment_2_gids);
    segment_3_cps = FontHelper::GidsToUnicodes(face.get(), segment_3_gids);
    segment_4_cps = FontHelper::GidsToUnicodes(face.get(), segment_4_gids);
  }

  FontData font;
  FontData full_font;
  FontData woff2_font;
  FontData vf_font;
  FontData noto_sans_jp;
  std::unique_ptr<ift::common::TestFontLoader> loader;

  GlyphSet segment_0_gids;
  GlyphSet segment_1_gids;
  GlyphSet segment_2_gids;
  GlyphSet segment_3_gids;
  GlyphSet segment_4_gids;

  CodepointSet segment_0_cps;
  CodepointSet segment_1_cps;
  CodepointSet segment_2_cps;
  CodepointSet segment_3_cps;
  CodepointSet segment_4_cps;

  uint32_t chunk0_cp = 0x47;
  uint32_t chunk1_cp = 0xb7;
  uint32_t chunk2_cp = 0xb2;
  uint32_t chunk3_cp = 0xeb;
  uint32_t chunk4_cp = 0xa8;

  FontData from_file(const char* filename) {
    return loader->LoadFontData(filename).value();
  }

  std::string GetVarInfo(const FontData& font_data) {
    auto face = font_data.face();
    constexpr uint32_t max_axes = 5;
    hb_ot_var_axis_info_t info[max_axes];

    uint32_t count = max_axes;
    hb_ot_var_get_axis_infos(face.get(), 0, &count, info);

    std::string result = "";
    bool first = true;
    for (uint32_t i = 0; i < count; i++) {
      std::string tag = FontHelper::ToString(info[i].tag);
      float min = info[i].min_value;
      float max = info[i].max_value;
      if (!first) {
        result = StrCat(result, ";");
      }
      first = false;
      result = StrCat(result, tag, "[", min, ",", max, "]");
    }

    return result;
  }
};

IntSet NameIds(const FontData& font_data) {
  auto face = font_data.face();
  IntSet name_ids;
  unsigned count = 0;
  const hb_ot_name_entry_t* entries = hb_ot_name_list_names(face.get(), &count);
  for (unsigned i = 0; i < count; i++) {
    name_ids.insert(entries[i].name_id);
  }
  return name_ids;
}

StatusOr<bool> PatchHasGvar(const flat_hash_map<std::string, FontData>& patches,
                            const std::string& url) {
  auto it = patches.find(url);
  if (it == patches.end()) {
    return absl::NotFoundError(
        StrCat("Patch ", url, " not found in encoding output."));
  }

  const auto& font_data = it->second;
  return font_data.str().find("gvar") != std::string::npos;
}

// TODO(garretrieger): additional tests:
// - rejects duplicate glyph data segment ids.

TEST_F(CompilerTest, OutgoingEdges) {
  Compiler compiler;
  compiler.AddNonGlyphDataSegment(IntSet{1, 2});
  compiler.AddNonGlyphDataSegment(IntSet{3, 4});
  compiler.AddNonGlyphDataSegment(IntSet{5, 6});
  compiler.AddNonGlyphDataSegment(IntSet{7, 8});

  SubsetDefinition s1{1, 2};
  SubsetDefinition s2{3, 4};
  SubsetDefinition s3{5, 6};
  SubsetDefinition s4{7, 8};

  auto combos = compiler.OutgoingEdges(s2, 1);
  std::vector<Compiler::Edge> expected = {{s1}, {s3}, {s4}};
  ASSERT_EQ(combos, expected);

  combos = compiler.OutgoingEdges({1}, 1);
  expected = {{{2}}, {s2}, {s3}, {s4}};
  ASSERT_EQ(combos, expected);

  combos = compiler.OutgoingEdges(s1, 2);
  expected = {// l1
              {{3, 4}},
              {{5, 6}},
              {{7, 8}},

              // l2
              {{3, 4}, {5, 6}},
              {{3, 4}, {7, 8}},
              {{5, 6}, {7, 8}}};
  ASSERT_EQ(combos, expected);

  combos = compiler.OutgoingEdges(s1, 3);
  expected = {// l1
              {{3, 4}},
              {{5, 6}},
              {{7, 8}},

              // l2
              {{3, 4}, {5, 6}},
              {{3, 4}, {7, 8}},
              {{5, 6}, {7, 8}},

              // l3
              {{3, 4}, {5, 6}, {7, 8}}};
  ASSERT_EQ(combos, expected);

  combos = compiler.OutgoingEdges({1, 3, 5, 7}, 3);
  expected = {// l1
              {{2}},
              {{4}},
              {{6}},
              {{8}},

              // l2
              {{2}, {4}},
              {{2}, {6}},
              {{2}, {8}},
              {{4}, {6}},
              {{4}, {8}},
              {{6}, {8}},

              // l3
              {{2}, {4}, {6}},
              {{2}, {4}, {8}},
              {{2}, {6}, {8}},
              {{4}, {6}, {8}}};
  ASSERT_EQ(combos, expected);
}

TEST_F(CompilerTest, OutgoingEdges_DesignSpace_PointToRange) {
  SubsetDefinition base{1, 2};
  base.design_space[kWght] = AxisRange::Point(300);

  Compiler compiler;
  compiler.AddNonGlyphDataSegment(IntSet{3, 4});
  compiler.AddDesignSpaceSegment({{kWght, *AxisRange::Range(300, 400)}});

  SubsetDefinition s1{3, 4};

  SubsetDefinition s2{};
  s2.design_space[kWght] = *AxisRange::Range(300, 400);

  auto combos = compiler.OutgoingEdges(base, 2);
  std::vector<Compiler::Edge> expected = {{s1}, {s2}, {s1, s2}};
  ASSERT_EQ(combos, expected);
}

TEST_F(CompilerTest, OutgoingEdges_DesignSpace_AddAxis_1) {
  SubsetDefinition base{1, 2};
  base.design_space[kWght] = *AxisRange::Range(200, 500);

  Compiler compiler;
  compiler.AddNonGlyphDataSegment(IntSet{3, 4});
  compiler.AddDesignSpaceSegment({{kWdth, *AxisRange::Range(300, 400)}});

  SubsetDefinition s1{3, 4};

  SubsetDefinition s2{};
  s2.design_space[kWdth] = *AxisRange::Range(300, 400);

  auto combos = compiler.OutgoingEdges(base, 2);
  std::vector<Compiler::Edge> expected = {{s1}, {s2}, {s1, s2}};
  ASSERT_EQ(combos, expected);
}

TEST_F(CompilerTest, OutgoingEdges_DesignSpace_AddAxis_OverlappingAxisRange) {
  SubsetDefinition base{1, 2};
  base.design_space[kWght] = *AxisRange::Range(200, 500);

  Compiler compiler;
  compiler.AddNonGlyphDataSegment(IntSet{3, 4});
  compiler.AddDesignSpaceSegment({
      {kWght, *AxisRange::Range(300, 700)},
      {kWdth, *AxisRange::Range(300, 400)},
  });

  SubsetDefinition s1{3, 4};

  SubsetDefinition s2{};
  s2.design_space[kWght] = *AxisRange::Range(500, 700);
  s2.design_space[kWdth] = *AxisRange::Range(300, 400);

  auto combos = compiler.OutgoingEdges(base, 2);
  std::vector<Compiler::Edge> expected = {{s1}, {s2}, {s1, s2}};
  ASSERT_EQ(combos, expected);
}

// TODO(garretrieger): Once the union implementation is updated to
//  support unioning the same axis add tests for that.

TEST_F(CompilerTest, OutgoingEdges_DesignSpace_AddAxis_MergeSpace) {
  SubsetDefinition base{1, 2};
  base.design_space[kWght] = AxisRange::Point(300);
  base.design_space[kWdth] = AxisRange::Point(75);

  Compiler compiler;
  compiler.AddDesignSpaceSegment({
      {kWght, *AxisRange::Range(300, 700)},
  });
  compiler.AddDesignSpaceSegment({
      {kWdth, *AxisRange::Range(50, 100)},
  });

  SubsetDefinition s1{};
  s1.design_space[kWght] = *AxisRange::Range(300, 700);

  SubsetDefinition s2{};
  s2.design_space[kWdth] = *AxisRange::Range(50, 100);

  auto combos = compiler.OutgoingEdges(base, 2);
  std::vector<Compiler::Edge> expected = {{s1}, {s2}, {s1, s2}};
  ASSERT_EQ(combos, expected);
}

TEST_F(CompilerTest, MissingFace) {
  Compiler compiler;
  auto s1 = compiler.AddGlyphDataPatch(1, segment_1_gids);
  ASSERT_TRUE(absl::IsFailedPrecondition(s1)) << s1;

  auto s3 = compiler.Compile();
  ASSERT_TRUE(absl::IsFailedPrecondition(s3.status())) << s3.status();
}

TEST_F(CompilerTest, GlyphDataSegments_GidsNotInFace) {
  Compiler compiler;
  {
    hb_face_t* face = font.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }

  auto s = compiler.AddGlyphDataPatch(1, segment_1_gids);
  ASSERT_TRUE(absl::IsInvalidArgument(s)) << s;
}

TEST_F(CompilerTest, DontClobberBaseSubset) {
  Compiler compiler;
  {
    hb_face_t* face = noto_sans_jp.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }

  auto s = compiler.AddGlyphDataPatch(1, segment_1_gids);
  ASSERT_TRUE(s.ok()) << s;

  s = compiler.SetInitSubset(IntSet{});
  ASSERT_TRUE(s.ok()) << s;

  s = compiler.SetInitSubset(IntSet{1});
  ASSERT_TRUE(s.ok()) << s;

  s = compiler.SetInitSubset(IntSet{});
  ASSERT_TRUE(absl::IsFailedPrecondition(s)) << s;
}

TEST_F(CompilerTest, DontClobberInitGlyphs) {
  Compiler compiler;
  auto face = font.face();
  compiler.SetFace(face.get());

  auto s = compiler.SetInitGlyphs(GlyphSet{});
  ASSERT_TRUE(s.ok()) << s;

  s = compiler.SetInitGlyphs(GlyphSet{0});
  ASSERT_TRUE(absl::IsFailedPrecondition(s)) << s;
}

TEST_F(CompilerTest, InitGlyphs_GidsNotInFace) {
  {
    Compiler compiler;
    auto face = font.face();
    compiler.SetFace(face.get());

    auto s = compiler.SetInitGlyphs(segment_1_gids);
    ASSERT_TRUE(absl::IsInvalidArgument(s)) << s;
  }

  {
    Compiler compiler;
    auto s = compiler.SetInitGlyphs(segment_1_gids);
    ASSERT_TRUE(s.ok()) << s;

    auto face = font.face();
    compiler.SetFace(face.get());
    auto encoding = compiler.Compile();
    ASSERT_TRUE(absl::IsInvalidArgument(encoding.status()))
        << encoding.status();
  }
}

TEST_F(CompilerTest,
       Encode_MixedMode_SeparateInitGlyphsExcludesLigatureAndLastGid) {
  // In Roboto-Regular.ttf: 'f' = 74, 'i' = 77, 'fi' = 444, 'l' = 80, 'fl' = 445
  Compiler compiler;
  auto orig_face = full_font.face();
  uint32_t gid_count = hb_face_get_glyph_count(orig_face.get());
  compiler.SetFace(orig_face.get());

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'f', 'i'}).ok());
  ASSERT_TRUE(compiler.SetInitGlyphs(GlyphSet{0, 74, 77}).ok());

  ASSERT_TRUE(compiler.AddGlyphDataPatch(1, {444}).ok());
  ASSERT_TRUE(compiler.AddGlyphDataPatch(2, {80, 445}).ok());

  PatchMap::Entry f_cond({'f'}, 0, PatchEncoding::GLYPH_KEYED);
  f_cond.ignored = true;
  ASSERT_TRUE(compiler.AddGlyphDataPatchCondition(f_cond).ok());

  PatchMap::Entry i_cond({'i'}, 0, PatchEncoding::GLYPH_KEYED);
  i_cond.ignored = true;
  ASSERT_TRUE(compiler.AddGlyphDataPatchCondition(i_cond).ok());

  PatchMap::Entry fi_cond;
  fi_cond.encoding = PatchEncoding::GLYPH_KEYED;
  fi_cond.coverage.conjunctive = true;
  fi_cond.coverage.child_indices = {0, 1};
  fi_cond.patch_indices = {1};
  ASSERT_TRUE(compiler.AddGlyphDataPatchCondition(fi_cond).ok());

  ASSERT_TRUE(compiler
                  .AddGlyphDataPatchCondition(
                      PatchMap::Entry({'l'}, 2, PatchEncoding::GLYPH_KEYED))
                  .ok());
  compiler.AddNonGlyphDataSegment(IntSet{'l'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();
  auto init_face = encoding->init_font.face();

  EXPECT_EQ(hb_face_get_glyph_count(init_face.get()), gid_count);
  EXPECT_EQ(FontHelper::ToCodepointsSet(init_face.get()), (IntSet{'f', 'i'}));
  EXPECT_TRUE(FontHelper::GetFeatureTags(init_face.get())
                  .contains(HB_TAG('l', 'i', 'g', 'a')));

  EXPECT_FALSE(FontHelper::GlyfData(init_face.get(), 0)->empty());
  EXPECT_FALSE(FontHelper::GlyfData(init_face.get(), 74)->empty());
  EXPECT_FALSE(FontHelper::GlyfData(init_face.get(), 77)->empty());
  EXPECT_TRUE(FontHelper::GlyfData(init_face.get(), 444)->empty());
  EXPECT_TRUE(FontHelper::GlyfData(init_face.get(), 80)->empty());
  EXPECT_TRUE(FontHelper::GlyfData(init_face.get(), gid_count - 1)->empty());
}

TEST_F(CompilerTest,
       Encode_MixedMode_SeparateInitGlyphsExcludesNotdefWhenOmitted) {
  Compiler compiler;
  auto orig_face = full_font.face();
  compiler.SetFace(orig_face.get());

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'f'}).ok());
  ASSERT_TRUE(compiler.SetInitGlyphs(GlyphSet{74}).ok());
  ASSERT_TRUE(compiler.AddGlyphDataPatch(1, {0, 77}).ok());
  ASSERT_TRUE(compiler
                  .AddGlyphDataPatchCondition(
                      PatchMap::Entry({'i'}, 1, PatchEncoding::GLYPH_KEYED))
                  .ok());
  compiler.AddNonGlyphDataSegment(IntSet{'i'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();
  auto init_face = encoding->init_font.face();

  EXPECT_TRUE(FontHelper::GlyfData(init_face.get(), 0)->empty());
  EXPECT_FALSE(FontHelper::GlyfData(init_face.get(), 74)->empty());
}

TEST_F(CompilerTest, Encode_OneSubset) {
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);

  auto s = compiler.SetInitSubset(IntSet{'a', 'd'});
  ASSERT_TRUE(s.ok()) << s;
  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{{"ad", {}}};
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_TwoSubsets) {
  IntSet s1 = {'b', 'c'};
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a', 'd'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{{"ad", {"abcd"}}, {"abcd", {}}};
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_DefaultRetainedNameIds) {
  // full_font has name ids beyond the subsetter's default set (0 through 6),
  // those are dropped unless retained name ids are configured.
  ASSERT_EQ(NameIds(full_font),
            (IntSet{0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 12, 13, 14}));

  Compiler compiler;
  hb_face_t* face = full_font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a', 'd'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});

  auto encoding = compiler.Compile();
  hb_face_destroy(face);
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  ASSERT_EQ(NameIds(encoding->init_font), (IntSet{0, 1, 2, 3, 4, 5, 6}));

  auto extended = ift::client::Extend(*encoding, IntSet{'b'});
  ASSERT_TRUE(extended.ok()) << extended.status();
  ASSERT_EQ(NameIds(*extended), (IntSet{0, 1, 2, 3, 4, 5, 6}));
}

TEST_F(CompilerTest, Encode_RetainedNameIds) {
  SubsetterSettings settings;
  settings.retained_name_ids = {1, 2, 13};

  Compiler compiler;
  hb_face_t* face = full_font.reference_face();
  compiler.SetFace(face);
  compiler.SetSubsetterSettings(settings);
  auto s = compiler.SetInitSubset(IntSet{'a', 'd'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});

  auto encoding = compiler.Compile();
  hb_face_destroy(face);
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  ASSERT_EQ(NameIds(encoding->init_font), (IntSet{1, 2, 13}));

  // The retained records must survive extension. Every font in the patch graph
  // is cut with the same name ids, so patches leave the name table as is.
  auto extended = ift::client::Extend(*encoding, IntSet{'b'});
  ASSERT_TRUE(extended.ok()) << extended.status();
  ASSERT_EQ(NameIds(*extended), (IntSet{1, 2, 13}));

  auto init_face = encoding->init_font.face();
  auto extended_face = extended->face();
  constexpr hb_tag_t kName = HB_TAG('n', 'a', 'm', 'e');
  ASSERT_EQ(FontHelper::TableData(init_face.get(), kName).str(),
            FontHelper::TableData(extended_face.get(), kName).str());
}

TEST_F(CompilerTest, Encode_RetainedNameIds_Mixed) {
  ASSERT_EQ(NameIds(noto_sans_jp), (IntSet{0, 1, 2, 3, 4, 5, 6, 257}));

  SubsetterSettings settings;
  settings.retained_name_ids = {1, 2, 257};

  Compiler compiler;
  {
    hb_face_t* face = noto_sans_jp.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }
  compiler.SetSubsetterSettings(settings);

  auto s = compiler.AddGlyphDataPatch(0, segment_0_gids);
  s.Update(compiler.AddGlyphDataPatch(1, segment_1_gids));
  s.Update(compiler.AddGlyphDataPatch(2, segment_2_gids));
  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry(segment_2_cps, 2, PatchEncoding::GLYPH_KEYED)));

  IntSet base_subset;
  base_subset.insert(segment_0_cps.begin(), segment_0_cps.end());
  base_subset.insert(segment_1_cps.begin(), segment_1_cps.end());
  s.Update(compiler.SetInitSubset(base_subset));
  compiler.AddNonGlyphDataSegment(segment_2_cps);
  ASSERT_TRUE(s.ok()) << s;

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  ASSERT_EQ(NameIds(encoding->init_font), (IntSet{1, 2, 257}));

  auto extended = ift::client::Extend(*encoding, IntSet{chunk2_cp});
  ASSERT_TRUE(extended.ok()) << extended.status();
  ASSERT_EQ(NameIds(*extended), (IntSet{1, 2, 257}));
}

TEST_F(CompilerTest, Encode_TwoSubsetsAndOptionalFeature) {
  IntSet s1 = {'B', 'C'};
  Compiler compiler;
  hb_face_t* face = full_font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'A', 'D'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddFeatureGroupSegment({HB_TAG('c', '2', 's', 'c')});

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"AD", {"ABCD", "AD|c2sc"}},
      {"AD|c2sc", {"ABCD|c2sc"}},
      {"ABCD", {"ABCD|c2sc"}},
      {"ABCD|c2sc", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_ThreeSubsets) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  ASSERT_EQ(encoding->patches.size(), 4);

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac"}},
      {"ab", {"abc"}},
      {"ac", {"abc"}},
      {"abc", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_ThreeSubsets_WithOverlaps) {
  IntSet s1 = {'b', 'c'};
  IntSet s2 = {'b', 'd'};
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  ASSERT_EQ(encoding->patches.size(), 4);

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"abc", "abd"}},
      {"abc", {"abcd"}},
      {"abd", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_ThreeSubsets_VF) {
  Compiler compiler;
  hb_face_t* face = vf_font.reference_face();
  compiler.SetFace(face);

  SubsetDefinition base_def{'a'};
  base_def.design_space[kWdth] = AxisRange::Point(100.0f);
  auto s = compiler.SetInitSubsetFromDef(base_def);
  ASSERT_TRUE(s.ok()) << s;

  compiler.AddNonGlyphDataSegment(IntSet{'b'});
  compiler.AddDesignSpaceSegment({{kWdth, *AxisRange::Range(75.0f, 100.0f)}});

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  ASSERT_EQ(encoding->patches.size(), 4);

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a|wght[100..900]",
       {"ab|wght[100..900]", "a|wght[100..900],wdth[75..100]"}},
      {"ab|wght[100..900]", {"ab|wght[100..900],wdth[75..100]"}},
      {"a|wght[100..900],wdth[75..100]", {"ab|wght[100..900],wdth[75..100]"}},
      {"ab|wght[100..900],wdth[75..100]", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_ThreeSubsets_Mixed) {
  Compiler compiler;
  {
    hb_face_t* face = noto_sans_jp.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }

  auto s = compiler.AddGlyphDataPatch(0, segment_0_gids);
  s.Update(compiler.AddGlyphDataPatch(1, segment_1_gids));
  s.Update(compiler.AddGlyphDataPatch(2, segment_2_gids));
  s.Update(compiler.AddGlyphDataPatch(3, segment_3_gids));
  s.Update(compiler.AddGlyphDataPatch(4, segment_4_gids));
  ASSERT_TRUE(s.ok()) << s;

  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry(segment_3_cps, 3, PatchEncoding::GLYPH_KEYED)));
  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry(segment_4_cps, 4, PatchEncoding::GLYPH_KEYED)));

  IntSet base_subset;
  base_subset.insert(segment_0_cps.begin(), segment_0_cps.end());
  base_subset.insert(segment_1_cps.begin(), segment_1_cps.end());
  base_subset.insert(segment_2_cps.begin(), segment_2_cps.end());
  s.Update(compiler.SetInitSubset(base_subset));

  IntSet extension_segment;
  extension_segment.insert(segment_3_cps.begin(), segment_3_cps.end());
  extension_segment.insert(segment_4_cps.begin(), segment_4_cps.end());
  compiler.AddNonGlyphDataSegment(extension_segment);

  ASSERT_TRUE(s.ok()) << s;

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  auto face = encoding->init_font.face();
  auto cps = FontHelper::ToCodepointsSet(face.get());
  ASSERT_TRUE(cps.contains(chunk0_cp));
  ASSERT_TRUE(cps.contains(chunk1_cp));
  ASSERT_TRUE(cps.contains(chunk2_cp));
  ASSERT_FALSE(cps.contains(chunk3_cp));
  ASSERT_FALSE(cps.contains(chunk4_cp));

  ASSERT_EQ(encoding->patches.size(), 3);

  // TODO(garretrieger): check the glyph keyed mapping entries in the base and
  // check
  //  they are unmodified in derived fonts.
  // TODO(garretrieger): apply a glyph keyed patch and then check that you
  //  can still form the graph with derived fonts containing the
  //  modified glyf, loca, and IFT table.

  {
    auto face = encoding->init_font.face();
    auto iftx_data =
        FontHelper::TableData(face.get(), HB_TAG('I', 'F', 'T', 'X'));
    ASSERT_FALSE(iftx_data.empty());
  }

  // expected patches:
  // - segment 3 (glyph keyed)
  // - segment 4 (glyph keyed)
  // - shared brotli to (segment 3 + 4)
  // TODO(garretrieger): Check graph instead
}

TEST_F(CompilerTest, Encode_ThreeSubsets_Mixed_VF) {
  Compiler compiler;
  {
    hb_face_t* face = vf_font.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }

  auto s = compiler.AddGlyphDataPatch(0, {37, 38, 39, 40});
  s.Update(compiler.AddGlyphDataPatch(1, {41, 42, 43, 44}));
  ASSERT_TRUE(s.ok()) << s;

  s.Update(compiler.AddGlyphDataPatchCondition(PatchMap::Entry(
      {0x41, 0x42, 0x43, 0x44}, 0, PatchEncoding::GLYPH_KEYED)));
  s.Update(compiler.AddGlyphDataPatchCondition(PatchMap::Entry(
      {0x45, 0x46, 0x47, 0x48}, 1, PatchEncoding::GLYPH_KEYED)));

  SubsetDefinition base_subset;
  base_subset.design_space[kWdth] = AxisRange::Point(100.0f);
  base_subset.design_space[kWght] = AxisRange::Point(300.0f);
  s.Update(compiler.SetInitSubsetFromDef(base_subset));

  IntSet extension_segment = {0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48};
  compiler.AddNonGlyphDataSegment(extension_segment);
  compiler.AddDesignSpaceSegment({{kWght, *AxisRange::Range(200.0f, 700.0f)}});

  ASSERT_TRUE(s.ok()) << s;

  auto encoding = compiler.Compile();

  graph g;
  auto sc = ToGraph(*encoding, g, true);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"", {"ABCDEFGH|0G.ift_tk", "|wght[200..700]|0K.ift_tk"}},
      {"ABCDEFGH", {"ABCDEFGH|wght[200..700]|08.ift_tk"}},
      {"ABCDEFGH|wght[200..700]", {}},
      {"|wght[200..700]", {"ABCDEFGH|wght[200..700]|0C.ift_tk"}},
  };
  ASSERT_EQ(g, expected);

  // Patches that don't modify variation space should not modify gvar:
  auto has_gvar = PatchHasGvar(encoding->patches, "0G.ift_tk");
  ASSERT_TRUE(has_gvar.ok()) << has_gvar.status();
  ASSERT_FALSE(*has_gvar);

  has_gvar = PatchHasGvar(encoding->patches, "0C.ift_tk");
  ASSERT_TRUE(has_gvar.ok()) << has_gvar.status();
  ASSERT_FALSE(*has_gvar);

  // Patches that modify variation space should replace gvar:
  has_gvar = PatchHasGvar(encoding->patches, "08.ift_tk");
  ASSERT_TRUE(has_gvar.ok()) << has_gvar.status();
  ASSERT_TRUE(*has_gvar);

  has_gvar = PatchHasGvar(encoding->patches, "0K.ift_tk");
  ASSERT_TRUE(has_gvar.ok()) << has_gvar.status();
  ASSERT_TRUE(*has_gvar);
}

TEST_F(CompilerTest, Encode_ThreeSubsets_Mixed_WithFeatureMappings) {
  Compiler compiler;
  {
    hb_face_t* face = noto_sans_jp.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }

  auto s = compiler.AddGlyphDataPatch(0, segment_0_gids);
  s.Update(compiler.AddGlyphDataPatch(1, segment_1_gids));
  s.Update(compiler.AddGlyphDataPatch(2, segment_2_gids));
  s.Update(compiler.AddGlyphDataPatch(3, segment_3_gids));
  s.Update(compiler.AddGlyphDataPatch(4, segment_4_gids));

  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry(segment_2_cps, 2, PatchEncoding::GLYPH_KEYED)));
  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry(segment_3_cps, 3, PatchEncoding::GLYPH_KEYED)));

  PatchMap::Entry feature(segment_3_cps, 4, PatchEncoding::GLYPH_KEYED);
  feature.coverage.features = {HB_TAG('s', 'm', 'c', 'p')};
  s.Update(compiler.AddGlyphDataPatchCondition(feature));

  ASSERT_TRUE(s.ok()) << s;

  // Partitions {0, 1}, {2, 3, 4}, +smcp
  IntSet base_subset;
  base_subset.insert(segment_0_cps.begin(), segment_0_cps.end());
  base_subset.insert(segment_1_cps.begin(), segment_1_cps.end());
  s.Update(compiler.SetInitSubset(base_subset));

  IntSet extension_segment;
  extension_segment.insert(segment_2_cps.begin(), segment_2_cps.end());
  extension_segment.insert(segment_3_cps.begin(), segment_3_cps.end());
  extension_segment.insert(segment_4_cps.begin(), segment_4_cps.end());
  compiler.AddNonGlyphDataSegment(extension_segment);
  compiler.AddFeatureGroupSegment({HB_TAG('s', 'm', 'c', 'p')});
  ASSERT_TRUE(s.ok()) << s;

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  ASSERT_EQ(encoding->patches.size(), 7);

  // expected patches:
  // - segment 2 (glyph keyed)
  // - segment 3 (glyph keyed)
  // - segment 4 (glyph keyed), triggered by smcp + segment 3
  // - table keyed patches...
  // TODO(garretrieger): Check graph instead
}

TEST_F(CompilerTest, Encode_IncludesDefaultFeatures) {
  Compiler compiler;
  {
    hb_face_t* face = noto_sans_jp.reference_face();
    compiler.SetFace(face);
    hb_face_destroy(face);
  }

  // Partitions {0, 1}, {2, 3, 4}, +vert
  IntSet base_subset;
  base_subset.insert(segment_0_cps.begin(), segment_0_cps.end());
  base_subset.insert(segment_1_cps.begin(), segment_1_cps.end());
  auto s = compiler.SetInitSubset(base_subset);

  IntSet extension_segment;
  extension_segment.insert(segment_2_cps.begin(), segment_2_cps.end());
  extension_segment.insert(segment_3_cps.begin(), segment_3_cps.end());
  extension_segment.insert(segment_4_cps.begin(), segment_4_cps.end());
  compiler.AddNonGlyphDataSegment(extension_segment);
  compiler.AddFeatureGroupSegment({HB_TAG('v', 'e', 'r', 't')});
  ASSERT_TRUE(s.ok()) << s;

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  // expected patches:
  // - + {2, 3, 4}
  // - No patch for vert should be included since it's a default feature.
  ASSERT_EQ(encoding->patches.size(), 1);

  // vert should be in the base font.
  auto face = encoding->init_font.face();
  ASSERT_TRUE(FontHelper::GetFeatureTags(face.get())
                  .contains(HB_TAG('v', 'e', 'r', 't')));
}

TEST_F(CompilerTest, Encode_FourSubsets) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  ASSERT_EQ(encoding->patches.size(), 12);

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad"}}, {"ab", {"abc", "abd"}}, {"ac", {"abc", "acd"}},
      {"ad", {"abd", "acd"}},    {"abc", {"abcd"}},      {"abd", {"abcd"}},
      {"acd", {"abcd"}},         {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_WithJumpAhead) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);
  compiler.SetJumpAhead(2);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  ASSERT_EQ(encoding->patches.size(), 18);

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad", "abc", "abd", "acd"}},
      {"ab", {"abc", "abd", "abcd"}},
      {"ac", {"abc", "acd", "abcd"}},
      {"ad", {"abd", "acd", "abcd"}},
      {"abc", {"abcd"}},
      {"abd", {"abcd"}},
      {"acd", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_WithJumpAhead_AndPreload) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);
  compiler.SetJumpAhead(2);
  compiler.SetUsePrefetchLists(true);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  ASSERT_EQ(encoding->patches.size(), 12);

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  // When preload lists are used all edges only move one subset at a time
  // (with the multi subset jumps covered by preloading).
  graph expected{
      {"a", {"ab", "ac", "ad"}}, {"ab", {"abc", "abd"}}, {"ac", {"abc", "acd"}},
      {"ad", {"abd", "acd"}},    {"abc", {"abcd"}},      {"abd", {"abcd"}},
      {"acd", {"abcd"}},         {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_2) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetMaxDepth(2);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad"}},
      {"ab", {"abcd"}},
      {"ac", {"abcd"}},
      {"ad", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_1) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetMaxDepth(1);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_3) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetMaxDepth(3);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad"}}, {"ab", {"abc", "abd"}}, {"ac", {"abc", "acd"}},
      {"ad", {"abd", "acd"}},    {"abc", {"abcd"}},      {"abd", {"abcd"}},
      {"acd", {"abcd"}},         {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_2_WithJumpAhead) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetJumpAhead(2);
  compiler.SetMaxDepth(2);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad", "abcd"}},
      {"ab", {"abcd"}},
      {"ac", {"abcd"}},
      {"ad", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_2_WithJumpAhead_AndPreload) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetJumpAhead(2);
  compiler.SetUsePrefetchLists(true);
  compiler.SetMaxDepth(2);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad", "abcd"}},
      {"ab", {"abcd"}},
      {"ac", {"abcd"}},
      {"ad", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_3_WithJumpAhead) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetJumpAhead(2);
  compiler.SetMaxDepth(3);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad", "abc", "abd", "acd"}},
      {"ab", {"abc", "abd", "abcd"}},
      {"ac", {"abc", "acd", "abcd"}},
      {"ad", {"abd", "acd", "abcd"}},
      {"abc", {"abcd"}},
      {"abd", {"abcd"}},
      {"acd", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, Encode_FourSubsets_MaxDepth_2_ClientExtend) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetMaxDepth(2);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  // Client requesting 'b' should take at most 1 round trip
  auto extended = ift::client::Extend(*encoding, IntSet{'b'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();

  // Client requesting 'b' and 'c' should take at most 2 round trips
  extended = ift::client::Extend(*encoding, IntSet{'b', 'c'}, 2, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();

  // Client requesting all 'b', 'c', 'd' should take at most 2 round trips
  extended =
      ift::client::Extend(*encoding, IntSet{'b', 'c', 'd'}, 2, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();
}

TEST_F(CompilerTest, Encode_FourSubsets_IncludeAllSegmentPatches) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetIncludeAllSegmentPatches(true);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad", "abcd"}},
      {"ab", {"abc", "abd", "abcd"}},
      {"ac", {"abc", "acd", "abcd"}},
      {"ad", {"abd", "acd", "abcd"}},
      {"abc", {"abcd"}},
      {"abd", {"abcd"}},
      {"acd", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest,
       Encode_FourSubsets_WithJumpAhead_AndPreload_IncludeAllSegmentPatches) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetJumpAhead(2);
  compiler.SetUsePrefetchLists(true);
  compiler.SetIncludeAllSegmentPatches(true);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"ab", "ac", "ad", "abcd"}},
      {"ab", {"abc", "abd"}},
      {"ac", {"abc", "acd"}},
      {"ad", {"abd", "acd"}},
      {"abc", {"abcd"}},
      {"abd", {"abcd"}},
      {"acd", {"abcd"}},
      {"abcd", {}},
  };
  ASSERT_EQ(g, expected);

  // All extension operations should only ever need 1 round trip
  auto extended = ift::client::Extend(*encoding, IntSet{'b'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();
  extended = ift::client::Extend(*encoding, IntSet{'b', 'c'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();
  extended = ift::client::Extend(*encoding, IntSet{'b', 'c', 'd'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();
}

TEST_F(CompilerTest, Encode_FourSubsets_IncludeAllSegmentPatches_ClientExtend) {
  IntSet s1 = {'b'};
  IntSet s2 = {'c'};
  IntSet s3 = {'d'};
  Compiler compiler;
  compiler.SetIncludeAllSegmentPatches(true);
  hb_face_unique_ptr face = font.face();
  compiler.SetFace(face.get());
  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(s1);
  compiler.AddNonGlyphDataSegment(s2);
  compiler.AddNonGlyphDataSegment(s3);

  auto encoding = compiler.Compile();

  ASSERT_TRUE(encoding.ok()) << encoding.status();

  // Client requesting 'b' should take at most 1 round trip
  auto extended = ift::client::Extend(*encoding, IntSet{'b'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();

  // Client requesting 'b' and 'c' should take at most 1 round trip
  extended = ift::client::Extend(*encoding, IntSet{'b', 'c'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();

  // Client requesting all 'b', 'c', 'd' should take at most 1 round trip
  extended =
      ift::client::Extend(*encoding, IntSet{'b', 'c', 'd'}, 1, UINT32_MAX);
  ASSERT_TRUE(extended.ok()) << extended.status();
}

void ClearCompatIdFromFormat2(uint8_t* data) {
  for (uint32_t index = 5; index < (5 + 16); index++) {
    data[index] = 0;
  }
}

TEST_F(CompilerTest, Encode_ComplicatedActivationConditions) {
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);

  auto s = compiler.SetInitSubset(IntSet{});
  s.Update(compiler.AddGlyphDataPatch(1, {69}));  // a
  s.Update(compiler.AddGlyphDataPatch(2, {70}));  // b
  s.Update(compiler.AddGlyphDataPatch(3, {71}));  // c
  s.Update(compiler.AddGlyphDataPatch(4, {72}));  // d
  s.Update(compiler.AddGlyphDataPatch(5, {50}));
  s.Update(compiler.AddGlyphDataPatch(6, {60}));

  compiler.AddNonGlyphDataSegment(IntSet{'a', 'b', 'c', 'd'});

  // 0
  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry({'b'}, 2, PatchEncoding::GLYPH_KEYED)));

  // 1
  s.Update(compiler.AddGlyphDataPatchCondition(
      PatchMap::Entry({'c'}, 4, PatchEncoding::GLYPH_KEYED)));

  {
    // 2
    PatchMap::Entry condition({'a'}, 5, PatchEncoding::GLYPH_KEYED);
    condition.ignored = true;
    s.Update(compiler.AddGlyphDataPatchCondition(condition));
  }
  {
    // 3
    PatchMap::Entry condition({'d'}, 6, PatchEncoding::GLYPH_KEYED);
    condition.ignored = true;
    s.Update(compiler.AddGlyphDataPatchCondition(condition));
  }

  {
    // 4
    PatchMap::Entry condition;
    condition.coverage.child_indices = {1, 2};
    condition.patch_indices = {5};
    s.Update(compiler.AddGlyphDataPatchCondition(condition));
  }

  {
    // 5
    PatchMap::Entry condition;
    condition.ignored = true;
    condition.patch_indices = {6};
    condition.coverage.child_indices = {0, 3};
    s.Update(compiler.AddGlyphDataPatchCondition(condition));
  }

  {
    // 5
    PatchMap::Entry condition;
    condition.patch_indices = {6};
    condition.coverage.child_indices = {4, 5};
    condition.coverage.conjunctive = true;
    s.Update(compiler.AddGlyphDataPatchCondition(condition));
  }

  ASSERT_TRUE(s.ok()) << s;
  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  auto encoded_face = encoding->init_font.face();

  auto ift_table =
      FontHelper::TableData(encoded_face.get(), HB_TAG('I', 'F', 'T', 'X'));
  std::string ift_table_copy = ift_table.string();
  ClearCompatIdFromFormat2((uint8_t*)ift_table_copy.data());
  ift_table.copy(ift_table_copy);

  // a = gid69 = cp97
  // b = gid70 = cp98
  // c = gid71 = cp99
  // d = gid72 = cp100
  uint8_t expected_format2[] = {
      0x02,                    // format
      0x00, 0x00, 0x00, 0x00,  // reserved
      0x0, 0x0, 0x0, 0x0,      // compat id[0]
      0x0, 0x0, 0x0, 0x0,      // compat id[1]
      0x0, 0x0, 0x0, 0x0,      // compat id[2]
      0x0, 0x0, 0x0, 0x0,      // compat id[3]
      0x03,                    // default patch format = glyph keyed
      0x00, 0x00, 0x07,        // entry count = 7
      0x00, 0x00, 0x00, 0x2E,  // entries offset
      0x00, 0x00, 0x00, 0x00,  // string data offset (NULL)

      0x00, 0x0B,  // uri template length
      128, 9, '.', '1', '.', 'i', 'f', 't', '_', 'g', 'k',  // uri template

      // entry[0] {{2}} -> 2,
      0b00010100,        // format (id delta, code points no bias)
      0x00, 0x00, 0x02,  // delta +1, id = 2
      0x11, 0x42, 0x41,  // sparse set {b}

      // entry[1] {{3}} -> 4
      0b00010100,        // format (id delta, code points no bias)
      0x00, 0x00, 0x02,  // delta +1, id = 4
      0x11, 0x42, 0x81,  // sparse set {c}

      // entry[2] {{1}} ignored
      0b01010000,        // format (ignored, code poitns no bias)
      0x11, 0x42, 0x21,  // sparse set {a}

      // entry[3] {{4}} ignored
      0b01010000,        // format (ignored, code poitns no bias)
      0x11, 0x42, 0x12,  // sparse set {d}

      // entry[4] {{1 OR 3}} -> 5
      0b00000110,        // format (copy indices, id delta)
      0x02,              // copy mode union, count 2
      0x00, 0x00, 0x01,  // copy entry[1] 'c'
      0x00, 0x00, 0x02,  // copy entry[2] 'a'
      0xff, 0xff, 0xfc,  // delta -2, id = 5

      // entry[5] {{2 OR 4}} ignored
      0b01000010,        // format (ignored, copy indices)
      0x02,              // copy mode union, count 2
      0x00, 0x00, 0x00,  // copy entry[0] 'b'
      0x00, 0x00, 0x03,  // copy entry[3] 'd'

      // entry[6] {{1 OR 3} AND {2 OR 4}} -> 6
      0b00000110,        // format (copy indices, id delta)
      0x82,              // copy mode append, count 2
      0x00, 0x00, 0x04,  // copy entry[4] {1 OR 3}
      0x00, 0x00, 0x05,  // copy entry[5] {2 OR 4}
      0xff, 0xff, 0xfe   // delta -1, id = 6
  };

  ASSERT_EQ(ift_table.span(), absl::Span<const uint8_t>(expected_format2, 98));
}

TEST_F(CompilerTest, RoundTripWoff2) {
  auto ttf = Compiler::RoundTripWoff2(font.str());
  ASSERT_TRUE(ttf.ok()) << ttf.status();

  ASSERT_GT(ttf->size(), 4);
  uint8_t true_type_tag[] = {0, 1, 0, 0};
  ASSERT_EQ(true_type_tag, Span<const uint8_t>((const uint8_t*)ttf->data(), 4));
}

TEST_F(CompilerTest, RoundTripWoff2_Fails) {
  auto ttf = Compiler::RoundTripWoff2(woff2_font.str());
  ASSERT_TRUE(absl::IsInternal(ttf.status())) << ttf.status();
}

TEST_F(CompilerTest, UrlTemplateOverride) {
  Compiler compiler;
  hb_face_t* face = font.reference_face();
  compiler.SetFace(face);

  auto s = compiler.SetInitSubset(IntSet{'a', 'd'});
  ASSERT_TRUE(s.ok()) << s;
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});

  // 3 (length) + 'p' + 'r' + 'e' + 128 (id opcode)
  std::vector<uint8_t> prefix = {3, 'p', 'r', 'e', 133};
  compiler.SetOverrideUrlTemplatePrefix(prefix);

  auto encoding = compiler.Compile();
  hb_face_destroy(face);

  ASSERT_TRUE(encoding.ok()) << encoding.status();
  auto encoded_face = encoding->init_font.face();

  auto ift_table = FontHelper::TableData(encoded_face.get(), FontHelper::kIFT);
  if (ift_table.empty()) {
    ift_table = FontHelper::TableData(encoded_face.get(), FontHelper::kIFTX);
  }
  ASSERT_FALSE(ift_table.empty());

  std::string expected_template = {3,   'p', 'r', 'e', (char)133, 7,  '.',
                                   'i', 'f', 't', '_', 't',       'k'};
  ASSERT_TRUE(ift_table.str().find(expected_template) != std::string::npos);
}

TEST_F(CompilerTest, PopulateTableKeyedPatchMap_OrdersByPatchSize) {
  Compiler compiler;
  auto face = noto_sans_jp.face();
  compiler.SetFace(face.get());

  auto s = compiler.SetInitSubset(IntSet{'a'});
  ASSERT_TRUE(s.ok()) << s;

  // Codepoint 'b' will be shared between both segments.
  IntSet small_segment = {'b'};
  IntSet large_segment = segment_4_cps;
  large_segment.insert('b');

  // Add the large segment first, and the small segment second.
  compiler.AddNonGlyphDataSegment(large_segment);
  compiler.AddNonGlyphDataSegment(small_segment);

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  // Request codepoint 'b', which matches both segments.
  btree_set<std::string> applied_uris;
  auto extended = ift::client::ExtendWithDesignSpace(*encoding, IntSet{'b'}, {},
                                                     {}, &applied_uris);
  ASSERT_TRUE(extended.ok()) << extended.status();

  // Since small_segment produces a smaller patch its entry is sorted first in
  // the PatchMap. The client will match it first and fetch its patch
  // ("04.ift_tk") instead of large_segment's patch ("03.ift_tk").
  EXPECT_EQ(applied_uris.size(), 1);
  EXPECT_TRUE(applied_uris.contains("04.ift_tk"));
  EXPECT_FALSE(applied_uris.contains("03.ift_tk"));
}

TEST_F(CompilerTest, MixedMode_StripsUnrecognizedTables) {
  auto orig_face = font.face();
  flat_hash_map<hb_tag_t, std::string> tables;
  for (hb_tag_t tag : FontHelper::GetTags(orig_face.get())) {
    tables[tag] = FontHelper::TableData(orig_face.get(), tag).string();
  }
  constexpr hb_tag_t kPfEd = HB_TAG('P', 'f', 'E', 'd');
  tables[kPfEd] = std::string(1024, 'x');
  FontData input_font = FontHelper::BuildFont(tables);
  auto input_face = input_font.face();
  ASSERT_TRUE(FontHelper::GetTags(input_face.get()).contains(kPfEd));

  Compiler compiler;
  compiler.SetFace(input_face.get());
  compiler.SetWoff2Encode(false);
  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'a'}).ok());
  compiler.AddNonGlyphDataSegment(IntSet{'b'});
  ASSERT_TRUE(compiler.AddGlyphDataPatch(1, {2}).ok());
  ASSERT_TRUE(compiler.AddGlyphDataPatchCondition(
                  PatchMap::Entry({'b'}, 1, PatchEncoding::GLYPH_KEYED))
                  .ok());

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();
  auto encoded_face = encoding->init_font.face();
  EXPECT_FALSE(FontHelper::GetTags(encoded_face.get()).contains(kPfEd));

  auto cut_init = Compiler::CutMixedModeInitSubset(
      input_face.get(), SubsetDefinition{'a'}, GlyphSet{0, 1});
  ASSERT_TRUE(cut_init.ok()) << cut_init.status();
  auto cut_face = cut_init->face();
  EXPECT_FALSE(FontHelper::GetTags(cut_face.get()).contains(kPfEd));
  EXPECT_EQ(hb_face_get_glyph_count(cut_face.get()),
            hb_face_get_glyph_count(input_face.get()));
}

TEST_F(CompilerTest, DuplicateNonGlyphDataSegments) {
  Compiler compiler;
  auto face = font.face();
  compiler.SetFace(face.get());
  compiler.SetWoff2Encode(false);

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'a'}).ok());
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});
  compiler.AddNonGlyphDataSegment(IntSet{'d'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  auto extended =
      ift::client::ExtendWithDesignSpace(*encoding, IntSet{'b', 'd'}, {}, {});
  ASSERT_TRUE(extended.ok()) << extended.status();
}

TEST_F(CompilerTest, OverlappingNonGlyphSegmentsCollapseToDuplicate) {
  Compiler compiler;
  auto face = font.face();
  compiler.SetFace(face.get());
  compiler.SetWoff2Encode(false);
  compiler.SetJumpAhead(2);
  compiler.SetUsePrefetchLists(true);

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'a'}).ok());
  // After applying {'c', 'd'}, both {'b', 'c'} and {'b', 'd'} reduce to {'b'}.
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'd'});
  compiler.AddNonGlyphDataSegment(IntSet{'c', 'd'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  auto extended =
      ift::client::ExtendWithDesignSpace(*encoding, IntSet{'b', 'c', 'd'}, {},
                                         {});
  ASSERT_TRUE(extended.ok()) << extended.status();
}

TEST_F(CompilerTest, OverlappingSupersetSegmentWithIncludeAll) {
  Compiler compiler;
  auto face = font.face();
  compiler.SetFace(face.get());
  compiler.SetWoff2Encode(false);
  compiler.SetIncludeAllSegmentPatches(true);
  compiler.SetMaxDepth(2);

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'a'}).ok());
  // RemainingSubsetDefinition({'a'}) equals {'b', 'c'}, matching the second
  // segment directly.
  compiler.AddNonGlyphDataSegment(IntSet{'b'});
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  auto extended =
      ift::client::ExtendWithDesignSpace(*encoding, IntSet{'b', 'c'}, {}, {});
  ASSERT_TRUE(extended.ok()) << extended.status();
}

TEST_F(CompilerTest, OverlappingNonGlyphSegmentsCollapseAtMaxDepth) {
  Compiler compiler;
  auto face = full_font.face();
  compiler.SetFace(face.get());
  compiler.SetWoff2Encode(false);
  compiler.SetMaxDepth(2);

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'a'}).ok());
  // After applying {'c', 'd'}, both {'b', 'c'} and {'b', 'd'} collapse to {'b'},
  // shrinking remaining subsets from 4 to 2 (depth == max_depth == 2) while
  // {'b'} and {'e'} remain.
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'd'});
  compiler.AddNonGlyphDataSegment(IntSet{'c', 'd'});
  compiler.AddNonGlyphDataSegment(IntSet{'e'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"abc", "abd", "acd", "ae"}},
      {"abc", {"abcde"}},
      {"abd", {"abcde"}},
      {"acd", {"abcde"}},
      {"ae", {"abcde"}},
      {"abcde", {}},
  };
  ASSERT_EQ(g, expected);
}

TEST_F(CompilerTest, OverlappingNonGlyphSegmentsCollapsePastMaxDepth) {
  Compiler compiler;
  auto face = full_font.face();
  compiler.SetFace(face.get());
  compiler.SetWoff2Encode(false);
  compiler.SetMaxDepth(2);
  compiler.SetIncludeAllSegmentPatches(false);

  ASSERT_TRUE(compiler.SetInitSubset(IntSet{'a'}).ok());
  // After applying {'c', 'd', 'f'}, {'b', 'c'}, {'b', 'd'}, and {'b', 'f'} all
  // collapse to {'b'}, shrinking remaining subsets from 5 to 2 (depth == 3 >
  // max_depth == 2) while {'b'} and {'e'} remain.
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'c'});
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'd'});
  compiler.AddNonGlyphDataSegment(IntSet{'b', 'f'});
  compiler.AddNonGlyphDataSegment(IntSet{'c', 'd', 'f'});
  compiler.AddNonGlyphDataSegment(IntSet{'e'});

  auto encoding = compiler.Compile();
  ASSERT_TRUE(encoding.ok()) << encoding.status();

  graph g;
  auto sc = ToGraph(*encoding, g);
  ASSERT_TRUE(sc.ok()) << sc;

  graph expected{
      {"a", {"abc", "abd", "abf", "acdf", "ae"}},
      {"abc", {"abcdef"}},
      {"abd", {"abcdef"}},
      {"abf", {"abcdef"}},
      {"acdf", {"abcdef"}},
      {"ae", {"abcdef"}},
      {"abcdef", {}},
  };
  ASSERT_EQ(g, expected);
}

}  // namespace ift::encoder
