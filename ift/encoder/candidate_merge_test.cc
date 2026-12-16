#include "ift/encoder/candidate_merge.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "ift/common/bazel_data_file_resolver.h"
#include "ift/common/font_data.h"
#include "ift/common/font_helper.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"
#include "ift/encoder/closure_glyph_segmenter.h"
#include "ift/encoder/merge_strategy.h"
#include "ift/encoder/merger.h"
#include "ift/encoder/mock_patch_size_cache.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/mock_probability_calculator.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/unicode_frequencies.h"

using absl::flat_hash_map;

using ift::config::DEP_GRAPH_ONLY;
using ift::config::DEP_GRAPH_ONLY_WITH_SIMPLIFICATION;

using ift::common::BazelDataFileResolver;
using ift::common::CodepointSet;
using ift::common::DataFileResolver;
using ift::common::FontData;
using ift::common::FontHelper;
using ift::common::GlyphSet;
using ift::common::hb_face_unique_ptr;
using ift::common::IntSet;
using ift::common::make_hb_face;
using ift::common::SegmentSet;
using ift::freq::MockProbabilityCalculator;
using ift::freq::ProbabilityBound;
using ift::freq::UnicodeFrequencies;
using ProbabilityProfile = ift::encoder::MergeStrategy::ProbabilityProfile;

namespace ift::encoder {

class CandidateMergeTest : public ::testing::Test {
 protected:
  CandidateMergeTest()
      : roboto(make_hb_face(nullptr)),
        resolver(*BazelDataFileResolver::CreateForTest()),
        empty_segment({}),
        a(empty_segment),
        b(empty_segment),
        c(empty_segment),
        d(empty_segment) {
    roboto = from_file("ift/common/testdata/Roboto-Regular.ttf");

    a.base_segment_index_ = 0;
    a.segments_to_merge_ = {1};
    a.merged_segment_ = empty_segment;
    a.input_segments_are_inert_ = false;
    a.new_patch_size_ = 0;
    a.cost_delta_ = 100.0;

    b.base_segment_index_ = 1;
    b.segments_to_merge_ = {2};
    b.merged_segment_ = empty_segment;
    b.input_segments_are_inert_ = false;
    b.new_patch_size_ = 0;
    b.cost_delta_ = 100.0;

    c.base_segment_index_ = 1;
    c.segments_to_merge_ = {3};
    c.merged_segment_ = empty_segment;
    c.input_segments_are_inert_ = false;
    c.new_patch_size_ = 0;
    c.cost_delta_ = 100.0;

    d.base_segment_index_ = 0;
    d.segments_to_merge_ = {1};
    d.merged_segment_ = empty_segment;
    d.input_segments_are_inert_ = false;
    d.new_patch_size_ = 0;
    d.cost_delta_ = 200.0;

    all.invert();
  }

  hb_face_unique_ptr from_file(const char* filename) {
    auto loader = ift::common::TestFontLoader::Default().value();
    return loader->LoadFace(filename).value();
  }

  hb_face_unique_ptr roboto;
  std::shared_ptr<DataFileResolver> resolver;
  Segment empty_segment;
  CandidateMerge a;
  CandidateMerge b;
  CandidateMerge c;
  CandidateMerge d;
  SegmentSet all;
};

// This is a simpler test which doesn't verify exact cost calculations but
// ensures that they have the correct sign using a case that is constructed to
// given very positive or very negative costs.
TEST_F(CandidateMergeTest, AssessMerge_CostDeltas) {
  std::vector<Segment> segments = {
      {{'a', 'b', 'c', 'd', 'e', 'f'}},
      {{'g', 'h', 'i', 'j', 'k', 'l'}},
      {{'m', 'n', 'o', 'p', 'q', 'r'}},
      {{'s', 't', 'u', 'v', 'w', 'x'}},
  };
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'a', 'b', 'c', 'd', 'e', 'f'}}, 0.95},
      {{{'g', 'h', 'i', 'j', 'k', 'l'}}, 0.95},
      {{{'m', 'n', 'o', 'p', 'q', 'r'}}, 0.95},
      {{{'s', 't', 'u', 'v', 'w', 'x'}}, 0.01},

      // 0 + 1
      {{{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'}}, 0.98},

      // 0 + 1 + 2
      {{{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n',
         'o', 'p', 'q', 'r'}},
       0.99},

      // 0 + 1 + 3
      {{{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 's', 't',
         'u', 'v', 'w', 'x'}},
       0.98},
  };
  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 4),
      all, all);

  // Case 1: merge high frequency segments {0, 1, 2}. The cost of the new
  // segments increased probability is outweighed by the reduction of
  // network overhead, Overall cost should be negative.
  auto r = CandidateMerge::AssessSegmentMerge(merger, 0, {1, 2}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;
  ASSERT_LT(merge.CostDelta(), 0);

  // Case 2: merging a high and low frequency segment will signicantly increase
  // the probably of loading the low frequency bytes which will not outweigh the
  // network overhead cost reduction. Overall cost should be positive.
  r = CandidateMerge::AssessSegmentMerge(merger, 0, {1, 3}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  merge = **r;
  ASSERT_GT(merge.CostDelta(), 0);
  double prev_cost_delta = merge.CostDelta();

  // Case 3: check that ordering (ie. what's 'base' and what's 'merged') does
  // not change the cost delta.
  r = CandidateMerge::AssessSegmentMerge(merger, 3, {0, 1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  merge = **r;
  ASSERT_GT(merge.CostDelta(), 0);
  ASSERT_EQ(merge.CostDelta(), prev_cost_delta);
}

TEST_F(CandidateMergeTest, AssessMerge_WithBestCandidate) {
  std::vector<Segment> segments = {
      {{'a', 'b', 'c', 'd', 'e', 'f'}},
      {{'g', 'h', 'i', 'j', 'k', 'l'}},
      {{'m', 'n', 'o', 'p', 'q', 'r'}},
      {{'s', 't', 'u', 'v', 'w', 'x'}},
  };

  double merged_01 = 1.0 - (1.0 - 0.95) * (1.0 - 0.95);
  double merged_03 = 1.0 - (1.0 - 0.95) * (1.0 - 0.01);
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'a', 'b', 'c', 'd', 'e', 'f'}}, 0.95},
      {{{'g', 'h', 'i', 'j', 'k', 'l'}}, 0.95},
      {{{'m', 'n', 'o', 'p', 'q', 'r'}}, 0.95},
      {{{'s', 't', 'u', 'v', 'w', 'x'}}, 0.01},

      // 0 + 1
      {{{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'}},
       merged_01},

      // 0 + 3
      {{{'a', 'b', 'c', 'd', 'e', 'f', 's', 't', 'u', 'v', 'w', 'x'}},
       merged_03},
  };
  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 4),
      all, all);

  unsigned base_size =
      *context->patch_size_cache->GetPatchSize({'a', 'b', 'c', 'd', 'e', 'f'});

  // Case 1: merge high frequency segments {0, 1}. Best current merge is set at
  // 0, assess merge should return a better candidate.
  auto r = CandidateMerge::AssessSegmentMerge(
      merger, 0, {1}, CandidateMerge::BaselineCandidate(4, 0.0));
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;
  ASSERT_LT(merge.CostDelta(), 0);

  // Case 2: merge high frequency segments {0, 1}. Best current merge is set at
  // -500, assess merge should not return a better candidate.
  r = CandidateMerge::AssessSegmentMerge(
      merger, 0, {1}, CandidateMerge::BaselineCandidate(4, -500.0));
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_FALSE(r->has_value());

  // Case 3: merging a high and low frequency segment will signicantly increase
  // the probably of loading the low frequency bytes which will not outweigh the
  // network overhead cost reduction. Overall cost should be positive. Baseline
  // is set at 0 so no candidate is expected from the return.
  r = CandidateMerge::AssessSegmentMerge(
      merger, 0, {3}, CandidateMerge::BaselineCandidate(4, 0.0));
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_FALSE(r->has_value());

  // Case 4: same as 4 but with order reversed, result should be the same.
  base_size =
      *context->patch_size_cache->GetPatchSize({'s', 't', 'u', 'v', 'w', 'x'});
  r = CandidateMerge::AssessSegmentMerge(
      merger, 3, {0}, CandidateMerge::BaselineCandidate(4, 0.0));
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_FALSE(r->has_value());
}

// More complex test that checks the actual computed cost value.
TEST_F(CandidateMergeTest, AssessMerge_CostDeltas_Complex) {
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'f', 'f'}, 75}, {{'i', 'i'}, 95}};

  std::vector<Segment> segments = {
      {{'f'}},
      {{'i'}},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();

  // There are four glyph sets in use here with this segmentation:
  // 1. f -> {74}
  // 2. i -> {77}
  // 3. f+i -> {444, 446}
  // 4. merged -> {74, 77, 444, 446}
  size_cache->SetPatchSize({74}, 200);
  size_cache->SetPatchSize({77}, 300);
  size_cache->SetPatchSize({444, 446}, 150);
  size_cache->SetPatchSize({74, 77, 444, 446}, 600);

  // Expected cost delta:
  // After the merge there's only one single patch containing everything,
  // so subtract costs of the patches prior to the merge and add the cost
  // of the newly merged patch
  double p_f_or_i = 0.75 + 0.95 - 0.75 * 0.95;  // probability of (f or i)
  double p_f_and_i = 0.75 * 0.95;               // probability of (f and i)
  double expected_cost_delta =
      -0.75 * (200 + 75)        // less cost of {f}
      - 0.95 * (300 + 75)       // less cost of {i}
      - p_f_and_i * (150 + 75)  // less cost of {f + i}
      + p_f_or_i * (600 + 75);  // add cost of the new merged patch

  context->patch_size_cache.reset(size_cache);
  auto r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;
  EXPECT_NEAR(merge.CostDelta(), expected_cost_delta, 1e-9);
}

// More complex test that checks the actual computed cost value, includes a
// modified condition.
TEST_F(CandidateMergeTest, AssessMerge_CostDeltas_Complex_ModifiedConditions) {
  std::vector<Segment> segments = {
      {{'a'}},
      {{'f'}},
      {{'i'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 50}, {{'f', 'f'}, 75}, {{'i', 'i'}, 95}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();

  // There are four glyph sets in use here with this segmentation:
  // 1. a -> {69}
  // 1. f -> {74}
  // 3. f+i -> {444, 446}
  // 4. merged -> {69, 74}
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({74}, 300);
  size_cache->SetPatchSize({444, 446}, 150);
  size_cache->SetPatchSize({69, 74}, 450);

  // Expected cost delta:
  // After the merge there's only one single patch containing everything,
  // so subtract costs of the patches prior to the merge and add the cost
  // of the newly merged patch
  double p_a_or_f = 0.50 + 0.75 - 0.50 * 0.75;  // probability of (a or f)
  double p_f_and_i = 0.75 * 0.95;               // probability of (f and i)
  double expected_cost_delta =
      -0.50 * (200 + 75)                // less cost of {a}
      - 0.75 * (300 + 75)               // less cost of {f}
      - p_f_and_i * (150 + 75)          // less cost of {f + i}
      + (p_a_or_f * 0.95) * (150 + 75)  // add cost of modified segment
      + p_a_or_f * (450 + 75);          // add cost of the new merged patch

  context->patch_size_cache.reset(size_cache);
  auto r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;
  EXPECT_NEAR(merge.CostDelta(), expected_cost_delta, 1e-9);
}

// Checks that when a strategy has multiple probability calculators the cost
// delta of a segment merge is the sum of the deltas computed against each
// calculator.
TEST_F(CandidateMergeTest, AssessMerge_CostDeltas_MultipleCalculators) {
  std::vector<Segment> segments = {
      {{'f'}},
      {{'i'}},
  };

  // Calculator one models a language where 'f' and 'i' are common.
  std::vector<std::pair<Segment, double>> probabilities_1 = {
      {{{'f'}}, 0.75},
      {{{'i'}}, 0.95},
      {{{'f', 'i'}}, 0.98},
  };
  // Calculator two models a language where 'f' and 'i' are uncommon.
  std::vector<std::pair<Segment, double>> probabilities_2 = {
      {{{'f'}}, 0.10},
      {{{'i'}}, 0.20},
      {{{'f', 'i'}}, 0.25},
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(
          std::make_shared<MockProbabilityCalculator>(probabilities_1)),
      75, 4);
  strategy.AddProbabilityProfile(ProbabilityProfile(
      std::make_shared<MockProbabilityCalculator>(probabilities_2)));

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(context, strategy, all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();

  // There are four glyph sets in use here with this segmentation:
  // 1. f -> {74}
  // 2. i -> {77}
  // 3. f+i -> {444, 446}
  // 4. merged -> {74, 77, 444, 446}
  size_cache->SetPatchSize({74}, 200);
  size_cache->SetPatchSize({77}, 300);
  size_cache->SetPatchSize({444, 446}, 150);
  size_cache->SetPatchSize({74, 77, 444, 446}, 600);

  // Patch sizes are identical for both calculators, only the probabilities
  // differ. So the expected total delta is the sum of the delta computed
  // against each calculator individually.
  double expected_delta_1 = -0.75 * (200 + 75)            // less cost of {f}
                            - 0.95 * (300 + 75)           // less cost of {i}
                            - (0.75 * 0.95) * (150 + 75)  // less cost {f + i}
                            + 0.98 * (600 + 75);          // add merged patch
  double expected_delta_2 = -0.10 * (200 + 75)            // less cost of {f}
                            - 0.20 * (300 + 75)           // less cost of {i}
                            - (0.10 * 0.20) * (150 + 75)  // less cost {f + i}
                            + 0.25 * (600 + 75);          // add merged patch

  context->patch_size_cache.reset(size_cache);
  auto r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;
  EXPECT_NEAR(merge.CostDelta(), expected_delta_1 + expected_delta_2, 1e-9);
}

// A calculator which has no frequency data for the codepoints involved in a
// merge contributes nothing to the cost delta.
TEST_F(CandidateMergeTest, AssessMerge_CostDeltas_UnrelatedCalculator) {
  std::vector<Segment> segments = {
      {{'f'}},
      {{'i'}},
  };

  std::vector<std::pair<Segment, double>> probabilities_1 = {
      {{{'f'}}, 0.75},
      {{{'i'}}, 0.95},
      {{{'f', 'i'}}, 0.98},
  };
  // This calculator has no data for 'f' or 'i', so all associated
  // probabilities are 0.
  std::vector<std::pair<Segment, double>> probabilities_2 = {
      {{{'z'}}, 0.90},
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(
          std::make_shared<MockProbabilityCalculator>(probabilities_1)),
      75, 4);
  strategy.AddProbabilityProfile(ProbabilityProfile(
      std::make_shared<MockProbabilityCalculator>(probabilities_2)));

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(context, strategy, all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({74}, 200);
  size_cache->SetPatchSize({77}, 300);
  size_cache->SetPatchSize({444, 446}, 150);
  size_cache->SetPatchSize({74, 77, 444, 446}, 600);

  double expected_cost_delta = -0.75 * (200 + 75)            // less cost of {f}
                               - 0.95 * (300 + 75)           // less cost of {i}
                               - (0.75 * 0.95) * (150 + 75)  // less {f + i}
                               + 0.98 * (600 + 75);          // add merged patch

  context->patch_size_cache.reset(size_cache);
  auto r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;
  EXPECT_NEAR(merge.CostDelta(), expected_cost_delta, 1e-9);
}

TEST_F(CandidateMergeTest, OperatorLess) {
  EXPECT_TRUE(a < b);
  EXPECT_TRUE(b < c);
  EXPECT_TRUE(a < c);
  EXPECT_TRUE(a < d);
  EXPECT_TRUE(b < d);
  EXPECT_TRUE(c < d);

  EXPECT_FALSE(b < a);
  EXPECT_FALSE(c < b);
  EXPECT_FALSE(c < a);
  EXPECT_FALSE(d < a);
  EXPECT_FALSE(d < b);
  EXPECT_FALSE(d < c);
}

TEST_F(CandidateMergeTest, AssessPatchMerge) {
  std::vector<Segment> segments = {
      {{'A', 'B'}}, {{'C'}}, {{'e'}}, {{0xe9}},  // eacute
      {{0x106}},                                 // Cacute
  };
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'A', 'B'}}, 0.95},
      {{{'C'}}, 0.95},
      {{{'e'}}, 0.10},
      {{{0x0e9}}, 0.01},  // eacute
      {{{0x106}}, 0.01},  // Cacute

      // 1 + 4
      {{{'C', 0x106}}, 0.95},

      // 0 + 1 + 4
      {{{'A', 'B', 'C', 0x106}}, 0.98},

      // 2 + 3
      {{{'e', 0xe9}}, 0.10},

      // 0 + 2 + 3
      {{{'A', 'B', 'e', 0xe9}}, 0.95},
  };
  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 1),
      all, all);

  // Try merging the patch for {0} and {1 OR 4}.
  auto r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0),
      ActivationCondition::or_segments({1, 4}, 0), std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  CandidateMerge merge = **r;

  // This merge should be favourable. The combined probability is the same, so
  // reduction of overhead makes the delta negative
  ASSERT_LT(merge.CostDelta(), 0);

  // Try merging the patch for {0} and {2 OR 3}.
  r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0),
      ActivationCondition::or_segments({2, 3}, 0), std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());
  merge = **r;

  // This merge should be not favourable. The combined probability is higher
  // then the combination.
  ASSERT_GT(merge.CostDelta(), 0);
}

TEST_F(CandidateMergeTest, AssessPatchMerge_RequiresPatches) {
  std::vector<Segment> segments = {
      {{'A', 'B'}},
      {{'C'}},
      {{0x106}},  // Cacute
  };
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'A', 'B'}}, 0.95},
      {{{'C'}}, 0.95},
      {{{0x106}}, 0.01},  // Cacute

      // 1 + 2
      {{{'C', 0x106}}, 0.95},

      // 0 + 1 + 2
      {{{'A', 'B', 'C', 0x106}}, 0.98},
  };
  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 1),
      all, all);

  // Try merging the patch for {0} and {1}.
  auto r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0),
      ActivationCondition::or_segments({1}, 0), std::nullopt);
  // segment 1 has no patch associated with it, so no merge is possible.
  ASSERT_TRUE(absl::IsInternal(r.status())) << r.status();

  // Try merging the patch for {0} and {0 or 1}.
  r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0),
      ActivationCondition::or_segments({0, 1}, 0), std::nullopt);
  // {0 or 1} has no patch associated with it, so no merge is possible.
  ASSERT_TRUE(absl::IsInternal(r.status())) << r.status();
}

TEST_F(CandidateMergeTest, AssessPatchMerge_NonDisjunctive) {
  std::vector<Segment> segments = {
      {{'A'}},
      {{'B'}},
      {{'C'}},
  };

  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'A'}}, 0.95},      {{{'B'}}, 0.85},      {{{'C'}}, 0.75},
      {{{'A', 'B'}}, 0.90}, {{{'A', 'C'}}, 0.92},
  };

  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 1),
      all, all);

  glyph_id_t gid_B = *FontHelper::GetNominalGlyph(roboto.get(), 'B');
  size_cache->SetPatchSize({gid_B}, 200);

  // Manually set up a conjunctive condition for gid_B: s1 AND s2.
  context->glyph_condition_set.AddAndCondition(gid_B, 1);
  context->glyph_condition_set.AddAndCondition(gid_B, 2);

  ActivationCondition conj_cond = ActivationCondition::and_segments({1, 2}, 0);

  // We also need a base patch to exist.
  glyph_id_t gid_A = *FontHelper::GetNominalGlyph(roboto.get(), 'A');
  size_cache->SetPatchSize({gid_A}, 100);
  size_cache->SetPatchSize({gid_A, gid_B}, 250);
  context->glyph_condition_set.AddAndCondition(gid_A, 0);

  // Update glyph groupings.
  auto sc = context->glyph_groupings.GroupGlyphs(context->SegmentationInfo(),
                                                 context->glyph_condition_set,
                                                 {gid_A, gid_B}, {0, 1, 2});
  ASSERT_TRUE(sc.ok()) << sc;

  context->patch_size_cache.reset(size_cache);

  auto r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0), conj_cond,
      std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());

  // Delta =
  // - (s0) * (size(gid_A) + 75)
  // - (s1 AND s2) * (size(gid_B) + 75)
  // + (s0 OR s1) and (s0 OR s2)) * (size(gid_A, gid_b) + 75)
  ASSERT_EQ((*r)->CostDelta(), -0.95 * (100 + 75) - (0.85 * 0.75) * (200 + 75) +
                                   (0.90 * 0.92) * (250 + 75));

  CandidateMerge merge = **r;
  ASSERT_EQ(merge.SegmentsToMerge(), SegmentSet({0, 1, 2}));
}

// Checks that patch merge cost deltas are the sum of the deltas computed
// against each of the strategies probability calculators.
TEST_F(CandidateMergeTest, AssessPatchMerge_MultipleCalculators) {
  std::vector<Segment> segments = {
      {{'A'}},
      {{'B'}},
      {{'C'}},
  };

  std::vector<std::pair<Segment, double>> probabilities_1 = {
      {{{'A'}}, 0.95},      {{{'B'}}, 0.85},      {{{'C'}}, 0.75},
      {{{'A', 'B'}}, 0.90}, {{{'A', 'C'}}, 0.92},
  };
  std::vector<std::pair<Segment, double>> probabilities_2 = {
      {{{'A'}}, 0.05},      {{{'B'}}, 0.15},      {{{'C'}}, 0.25},
      {{{'A', 'B'}}, 0.30}, {{{'A', 'C'}}, 0.40},
  };

  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(
          std::make_shared<MockProbabilityCalculator>(probabilities_1)),
      75, 1);
  strategy.AddProbabilityProfile(ProbabilityProfile(
      std::make_shared<MockProbabilityCalculator>(probabilities_2)));

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(context, strategy, all, all);

  glyph_id_t gid_B = *FontHelper::GetNominalGlyph(roboto.get(), 'B');
  size_cache->SetPatchSize({gid_B}, 200);

  // Manually set up a conjunctive condition for gid_B: s1 AND s2.
  context->glyph_condition_set.AddAndCondition(gid_B, 1);
  context->glyph_condition_set.AddAndCondition(gid_B, 2);

  ActivationCondition conj_cond = ActivationCondition::and_segments({1, 2}, 0);

  // We also need a base patch to exist.
  glyph_id_t gid_A = *FontHelper::GetNominalGlyph(roboto.get(), 'A');
  size_cache->SetPatchSize({gid_A}, 100);
  size_cache->SetPatchSize({gid_A, gid_B}, 250);
  context->glyph_condition_set.AddAndCondition(gid_A, 0);

  // Update glyph groupings.
  auto sc = context->glyph_groupings.GroupGlyphs(context->SegmentationInfo(),
                                                 context->glyph_condition_set,
                                                 {gid_A, gid_B}, {0, 1, 2});
  ASSERT_TRUE(sc.ok()) << sc;

  context->patch_size_cache.reset(size_cache);

  auto r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0), conj_cond,
      std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());

  // Delta for a single calculator m =
  // - P_m(s0) * (size(gid_A) + 75)
  // - P_m(s1 AND s2) * (size(gid_B) + 75)
  // + P_m((s0 OR s1) AND (s0 OR s2)) * (size(gid_A, gid_b) + 75)
  //
  // The total delta is the sum of the deltas for each calculator.
  double expected_delta_1 = -0.95 * (100 + 75) - (0.85 * 0.75) * (200 + 75) +
                            (0.90 * 0.92) * (250 + 75);
  double expected_delta_2 = -0.05 * (100 + 75) - (0.15 * 0.25) * (200 + 75) +
                            (0.30 * 0.40) * (250 + 75);

  EXPECT_NEAR((*r)->CostDelta(), expected_delta_1 + expected_delta_2, 1e-9);
}

TEST_F(CandidateMergeTest, AssessPatchMerge_NonDisjunctive_WithSimplification) {
  std::vector<Segment> segments = {
      {{'A'}},
      {{'B'}},
      {{'C'}},
  };
  std::vector<Segment> segments_with_merges = segments;
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'A'}}, 0.95},      {{{'B'}}, 0.85},      {{{'C'}}, 0.75},
      {{{'A', 'B'}}, 0.90}, {{{'A', 'C'}}, 0.92},
  };

  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION,
                                  resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 1),
      all, all);

  glyph_id_t gid_B = *FontHelper::GetNominalGlyph(roboto.get(), 'B');
  size_cache->SetPatchSize({gid_B}, 200);

  // Manually set up a conjunctive condition for gid_B: s1 AND s2.
  context->glyph_condition_set.AddAndCondition(gid_B, 1);
  context->glyph_condition_set.AddAndCondition(gid_B, 2);

  ActivationCondition conj_cond = ActivationCondition::and_segments({1, 2}, 0);

  // We also need a base patch to exist.
  glyph_id_t gid_A = *FontHelper::GetNominalGlyph(roboto.get(), 'A');
  size_cache->SetPatchSize({gid_A}, 100);
  size_cache->SetPatchSize({gid_A, gid_B}, 250);
  context->glyph_condition_set.AddAndCondition(gid_A, 0);

  // Update glyph groupings.
  auto sc = context->glyph_groupings.GroupGlyphs(context->SegmentationInfo(),
                                                 context->glyph_condition_set,
                                                 {gid_A, gid_B}, {0, 1, 2});
  ASSERT_TRUE(sc.ok()) << sc;

  context->patch_size_cache.reset(size_cache);

  // s0 merge with (s1 AND s2) => (s0 OR s1) AND (s0 OR s2) =simplifies=> (s0 or
  // s1)
  auto r = CandidateMerge::AssessPatchMerge(
      merger, ActivationCondition::exclusive_segment(0, 0), conj_cond,
      std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());

  // Delta =
  // - (s0) * (size(gid_A) + 75)
  // - (s1 AND s2) * (size(gid_B) + 75)
  // + (s0 OR s1)) * (size(gid_A, gid_b) + 75)
  ASSERT_EQ((*r)->CostDelta(), -0.95 * (100 + 75) - (0.85 * 0.75) * (200 + 75) +
                                   (0.90) * (250 + 75));

  CandidateMerge merge = **r;
  ASSERT_EQ(merge.SegmentsToMerge(), SegmentSet({0, 1, 2}));

  auto s = merge.Apply(merger);
  ASSERT_TRUE(s.ok()) << s.status();

  // gid A and gid B should now be in the same partition.
  ASSERT_EQ(*context->glyph_groupings.CombinedPatches().Find(gid_A),
            *context->glyph_groupings.CombinedPatches().Find(gid_B));
}

TEST_F(CandidateMergeTest, ComputeInitFontCostDelta) {
  std::vector<Segment> segments = {
      {{'b'}},
      {{'f'}},
      {{'i'}},
  };

  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'b'}}, 0.95},
      {{{'f'}}, 0.85},
      {{{'i'}}, 0.75},
  };

  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 4),
      all, all);

  glyph_id_t g_a = 69;
  glyph_id_t g_b = 70;
  glyph_id_t g_f = 74;
  glyph_id_t g_i = 77;
  glyph_id_t g_fi = 444;
  glyph_id_t g_ffi = 446;

  uint32_t init_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({0, g_a});
  uint32_t plus_b_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({0, g_a, g_b});
  uint32_t plus_f_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({0, g_a, g_f});
  uint32_t plus_f_i_size =
      *context->patch_size_cache_for_init_font->GetPatchSize(
          {0, g_a, g_f, g_i});
  uint32_t plus_fi_ffi_size =
      *context->patch_size_cache_for_init_font->GetPatchSize(
          {0, g_a, g_fi, g_ffi});

  uint32_t b_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({g_b});
  uint32_t f_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({g_f});
  uint32_t i_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({g_i});
  uint32_t fi_ffi_size =
      *context->patch_size_cache_for_init_font->GetPatchSize({g_fi, g_ffi});

  /* Case 1: simple exclusive inert patch move */
  flat_hash_map<GlyphSet, uint32_t> smallest;
  ActivationCondition cond_b = ActivationCondition::exclusive_segment(0, 0);
  auto best =
      CandidateMerge::ComputeBestCaseInitFontCostDelta(merger, cond_b, {g_b});
  ASSERT_TRUE(best.ok()) << best.status();
  EXPECT_NEAR(*best, 0.5 * b_size - 0.95 * (b_size + 75), 1e-9);

  auto r = CandidateMerge::ComputeInitFontCostDelta(merger, init_size, cond_b,
                                                    {g_b}, smallest);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_NEAR(*r, (plus_b_size - init_size) - 0.95 * (b_size + 75), 1e-9);

  /* Case 2: exclusive non-inert patch move does not affect other patches */
  smallest.clear();
  ActivationCondition cond_f = ActivationCondition::exclusive_segment(1, 0);
  best =
      CandidateMerge::ComputeBestCaseInitFontCostDelta(merger, cond_f, {g_f});
  ASSERT_TRUE(best.ok()) << best.status();
  EXPECT_NEAR(*best, 0.5 * f_size - 0.85 * (f_size + 75), 1e-9);

  r = CandidateMerge::ComputeInitFontCostDelta(merger, init_size, cond_f, {g_f},
                                               smallest);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_NEAR(*r, (plus_f_size - init_size) - 0.85 * (f_size + 75), 1e-9);

  /* Case 3: conjunctive non-exclusive patch move */
  smallest.clear();
  ActivationCondition cond_fi = ActivationCondition::and_segments({1, 2}, 0);
  best = CandidateMerge::ComputeBestCaseInitFontCostDelta(merger, cond_fi,
                                                          {g_fi, g_ffi});
  ASSERT_TRUE(best.ok()) << best.status();
  EXPECT_NEAR(*best, 0.5 * fi_ffi_size - (0.85 * 0.75) * (fi_ffi_size + 75),
              1e-9);

  r = CandidateMerge::ComputeInitFontCostDelta(merger, init_size, cond_fi,
                                               {g_fi, g_ffi}, smallest);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_NEAR(
      *r, (plus_fi_ffi_size - init_size) - (0.85 * 0.75) * (fi_ffi_size + 75),
      1e-9);

  /* Case 4: incremental move after moving g_f does not closure-expand fi */
  ASSERT_TRUE(context->MoveGlyphsToInitFont({g_f}).ok());
  smallest.clear();
  ActivationCondition cond_i = ActivationCondition::exclusive_segment(2, 0);
  r = CandidateMerge::ComputeInitFontCostDelta(merger, plus_f_size, cond_i,
                                               {g_i}, smallest);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_NEAR(*r, (plus_f_i_size - plus_f_size) - 0.75 * (i_size + 75), 1e-9);
}

TEST_F(CandidateMergeTest, ComputeInitFontCostDelta_TracksSmallestDelta) {
  std::vector<Segment> segments = {
      {{'b'}},
      {{'f'}},
      {{'i'}},
  };
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'b'}}, 0.95},
      {{{'f'}}, 0.85},
      {{{'i'}}, 0.75},
  };

  auto probability_calculator =
      std::make_unique<freq::MockProbabilityCalculator>(segment_probabilities);

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::move(probability_calculator)), 75, 4),
      all, all);

  glyph_id_t g_a = 69;
  glyph_id_t g_b = 70;

  MockPatchSizeCache* mock_cache = new MockPatchSizeCache();
  context->patch_size_cache_for_init_font.reset(mock_cache);

  uint32_t init_size = 1000;
  mock_cache->SetPatchSize({0, g_a}, init_size);
  mock_cache->SetPatchSize({0, g_a, g_b}, 1100);

  ActivationCondition cond_b = ActivationCondition::exclusive_segment(0, 0);
  flat_hash_map<GlyphSet, uint32_t> smallest_size_increases;

  // First call: size increase is 100.
  auto r = CandidateMerge::ComputeInitFontCostDelta(
      merger, init_size, cond_b, {g_b}, smallest_size_increases);
  ASSERT_TRUE(r.ok()) << r.status();
  double first_delta = *r;
  EXPECT_EQ(smallest_size_increases.at({g_b}), 100);

  // Second call: simulated size increase is 200 (1200 - 1000).
  // But it should use the stored smallest increase (100).
  mock_cache->SetPatchSize({0, g_a, g_b}, 1200);
  r = CandidateMerge::ComputeInitFontCostDelta(merger, init_size, cond_b, {g_b},
                                               smallest_size_increases);
  ASSERT_TRUE(r.ok()) << r.status();
  double second_delta = *r;

  EXPECT_EQ(smallest_size_increases.at({g_b}), 100);
  EXPECT_EQ(first_delta, second_delta);

  // Third call: simulated size increase is 50 (1050 - 1000).
  // It should update the stored smallest increase to 50 and return a smaller
  // delta.
  mock_cache->SetPatchSize({0, g_a, g_b}, 1050);
  r = CandidateMerge::ComputeInitFontCostDelta(merger, init_size, cond_b, {g_b},
                                               smallest_size_increases);
  ASSERT_TRUE(r.ok()) << r.status();
  double third_delta = *r;

  EXPECT_EQ(smallest_size_increases.at({g_b}), 50);

  EXPECT_LT(third_delta, first_delta);
}

TEST_F(CandidateMergeTest, ComputeCostDelta_EarlyExitAndBoundary) {
  std::vector<Segment> segments = {
      {{'a'}},
      {{'f'}},
      {{'i'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 50}, {{'f', 'f'}, 75}, {{'i', 'i'}, 95}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({74}, 300);
  size_cache->SetPatchSize({444, 446}, 150);
  size_cache->SetPatchSize({69, 74}, 450);
  context->patch_size_cache.reset(size_cache);

  auto exact_false =
      CandidateMerge::ComputeCostDelta<false>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(exact_false.ok()) << exact_false.status();
  auto exact_true =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(exact_true.ok()) << exact_true.status();

  // Well below the actual delta: should cancel early.
  auto cancelled_false = CandidateMerge::ComputeCostDelta<false>(
      merger, {0, 1}, *exact_false - 10.0);
  EXPECT_TRUE(absl::IsCancelled(cancelled_false.status()));
  auto cancelled_true = CandidateMerge::ComputeCostDelta<true>(
      merger, {0, 1}, *exact_true - 10.0);
  EXPECT_TRUE(absl::IsCancelled(cancelled_true.status()));

  // Within the FP rounding margin of the actual delta (e.g. equal to or 1 ULP
  // below): should NOT cancel early, and should return the exact sorted sum.
  auto boundary_false = CandidateMerge::ComputeCostDelta<false>(
      merger, {0, 1}, std::nextafter(*exact_false, -INFINITY));
  ASSERT_TRUE(boundary_false.ok()) << boundary_false.status();
  EXPECT_EQ(*boundary_false, *exact_false);

  auto boundary_true = CandidateMerge::ComputeCostDelta<true>(
      merger, {0, 1}, std::nextafter(*exact_true, -INFINITY));
  ASSERT_TRUE(boundary_true.ok()) << boundary_true.status();
  EXPECT_EQ(*boundary_true, *exact_true);

  // AssessSegmentMerge should reject at exact tie and accept 1 ULP above.
  auto tied = CandidateMerge::AssessSegmentMerge(
      merger, 0, {1}, CandidateMerge::BaselineCandidate(0, *exact_false));
  ASSERT_TRUE(tied.ok()) << tied.status();
  EXPECT_FALSE(tied->has_value());

  auto better_by_1_ulp = CandidateMerge::AssessSegmentMerge(
      merger, 0, {1},
      CandidateMerge::BaselineCandidate(
          0, std::nextafter(*exact_false, INFINITY)));
  ASSERT_TRUE(better_by_1_ulp.ok()) << better_by_1_ulp.status();
  ASSERT_TRUE(better_by_1_ulp->has_value());
  EXPECT_EQ((*better_by_1_ulp)->CostDelta(), *exact_false);
}

TEST_F(CandidateMergeTest, AssessMerge_Heuristic_NonExclusiveMaxPatchSize) {
  // s0: 'a' -> {69}
  // s1: 'i' -> {77}, s1 AND s3 -> {444, 446}
  // s2: 'l' -> {80}, s2 AND s3 -> {445, 447}
  // s3: 'f' -> {74}
  std::vector<Segment> segments = {
      {{'a'}},
      {{'i'}},
      {{'l'}},
      {{'f'}},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger =
      *Merger::New(context, MergeStrategy::Heuristic(100, 500), all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69, 77}, 300);
  size_cache->SetPatchSize({77, 80}, 300);
  size_cache->SetPatchSize({444, 446}, 600);
  size_cache->SetPatchSize({445, 447}, 200);
  size_cache->SetPatchSize({444, 445, 446, 447}, 600);
  context->patch_size_cache.reset(size_cache);

  // Case 1: Merging s1 ('i') and s2 ('l') keeps the exclusive patch {77, 80}
  // under max_patch_size (300 <= 500), but collapses (s1 AND s3) and
  // (s2 AND s3) into {444, 445, 446, 447} which exceeds max_patch_size
  // (600 > 500). Should be rejected.
  auto r = CandidateMerge::AssessSegmentMerge(merger, 1, {2}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_FALSE(r->has_value());

  // Case 2: Merging s0 ('a') and s1 ('i') updates (s1 AND s3) to (s0 AND s3)
  // without growing its glyph set {444, 446}. Even though {444, 446} is
  // > 500 bytes, it did not grow as a result of the merge, so the merge should
  // be allowed.
  r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_TRUE(r->has_value());

  // Case 3: When the collapsed non-exclusive patch {444, 445, 446, 447} fits
  // within max_patch_size (450 <= 500), merging s1 and s2 succeeds.
  size_cache->SetPatchSize({444, 445, 446, 447}, 450);
  r = CandidateMerge::AssessSegmentMerge(merger, 1, {2}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_TRUE(r->has_value());
}

TEST_F(CandidateMergeTest,
       AssessMerge_Heuristic_NonExclusiveMaxPatchSize_UnicodeRange) {
  // s0: 'a' -> {69}
  // s1: 'i' -> {77}, s1 AND s3 -> {444, 446}
  // s2: 'l' -> {80}, s2 AND s3 -> {445, 447}
  // s3: 'f' -> {74}
  std::vector<Segment> segments = {
      {{'a'}},
      {{'i'}},
      {{'l'}},
      {{'f'}},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver,
                                  ift::config::UNICODE_RANGE);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver, ift::config::UNICODE_RANGE);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger =
      *Merger::New(context, MergeStrategy::Heuristic(100, 500), all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({77, 80}, 300);
  size_cache->SetPatchSize({444, 445, 446, 447}, 600);
  size_cache->SetPatchSize({74, 77, 444, 446}, 600);
  context->patch_size_cache.reset(size_cache);

  // Case 1: Merging s1 ('i') and s2 ('l') produces exclusive patch {77, 80}
  // (300 <= 500) and non-exclusive patch {444, 445, 446, 447} (600 > 500).
  // In UNICODE_RANGE mode, non-exclusive patches are omitted, so the merge
  // succeeds and only the unitary patch is sized.
  size_cache->ResetCallCount();
  auto r = CandidateMerge::AssessSegmentMerge(merger, 1, {2}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_TRUE(r->has_value());
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 1u);

  // Case 2: Merging s1 ('i') and s3 ('f') collapses (s1 AND s3) into the
  // unitary patch {74, 77, 444, 446} (600 > 500), which must still be rejected.
  r = CandidateMerge::AssessSegmentMerge(merger, 1, {3}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_FALSE(r->has_value());

  // Case 3: When the collapsed unitary patch fits within max_patch_size
  // (450 <= 500), merging s1 and s3 succeeds.
  size_cache->SetPatchSize({74, 77, 444, 446}, 450);
  r = CandidateMerge::AssessSegmentMerge(merger, 1, {3}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_TRUE(r->has_value());
}

TEST_F(CandidateMergeTest, AssessMerge_Heuristic_PureDepGraphModeSkipsClosure) {
  // s0: 'i' -> {77}, s0 AND s2 -> {444, 446}
  // s1: 'l' -> {80}, s1 AND s2 -> {445, 447}
  // s2: 'f' -> {74}
  std::vector<Segment> segments = {
      {{'i'}},
      {{'l'}},
      {{'f'}},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger =
      *Merger::New(context, MergeStrategy::Heuristic(100, 500), all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({77, 80}, 600);
  size_cache->SetPatchSize({444, 445, 446, 447}, 450);
  context->patch_size_cache.reset(size_cache);

  uint64_t hits_before = context->glyph_closure_cache->CacheHits();
  uint64_t misses_before = context->glyph_closure_cache->CacheMisses();

  // Case 1: Merged unitary patch {77, 80} exceeds max_patch_size (600 > 500).
  auto r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_FALSE(r->has_value());

  // Case 2: Merged unitary patch fits (300 <= 500), but collapsed non-exclusive
  // patch {444, 445, 446, 447} exceeds max_patch_size (600 > 500).
  size_cache->SetPatchSize({77, 80}, 300);
  size_cache->SetPatchSize({444, 445, 446, 447}, 600);
  r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  EXPECT_FALSE(r->has_value());

  // Case 3: Both fit within max_patch_size.
  size_cache->SetPatchSize({444, 445, 446, 447}, 450);
  r = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r.ok()) << r.status();
  ASSERT_TRUE(r->has_value());

  // In pure dep-graph mode, AssessSegmentMerge should never invoke
  // AnalyzeSegment / GlyphClosureCache.
  EXPECT_EQ(context->glyph_closure_cache->CacheHits(), hits_before);
  EXPECT_EQ(context->glyph_closure_cache->CacheMisses(), misses_before);
}

TEST_F(CandidateMergeTest, AssessMerge_CostDeltas_UnicodeRangeIgnoresNonExclusivePatches) {
  // s0: 'a' -> {69}
  // s1: 'f' -> {74}
  // s2: 'i' -> {77}
  // Non-exclusive patch (s1 AND s2): 'f' + 'i' -> {444, 446}
  std::vector<Segment> segments = {
      {{'a'}},
      {{'f'}},
      {{'i'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 50}, {{'f', 'f'}, 75}, {{'i', 'i'}, 95}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver,
                                  ift::config::UNICODE_RANGE);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver, ift::config::UNICODE_RANGE);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({}, 100);
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({74}, 300);
  size_cache->SetPatchSize({77}, 250);
  size_cache->SetPatchSize({444, 446}, 150);
  size_cache->SetPatchSize({69, 74}, 450);
  size_cache->SetPatchSize({74, 77, 444, 446}, 600);
  context->patch_size_cache.reset(size_cache);

  // Case 1: Merging s0 ('a') and s1 ('f') modifies (s1 AND s2) -> (s0 AND s2),
  // which remains non-exclusive. In UNICODE_RANGE mode non-exclusive patches
  // are dropped, so the cost delta only reflects removing {a} and {f} and
  // adding {a, f}.
  double p_a_or_f = 0.50 + 0.75 - 0.50 * 0.75;
  double expected_delta_a_f = -0.50 * (200 + 75) - 0.75 * (300 + 75) +
                              p_a_or_f * (450 + 75);
  auto r_a_f = CandidateMerge::AssessSegmentMerge(merger, 0, {1}, std::nullopt);
  ASSERT_TRUE(r_a_f.ok()) << r_a_f.status();
  ASSERT_TRUE(r_a_f->has_value());
  EXPECT_NEAR((*r_a_f)->CostDelta(), expected_delta_a_f, 1e-9);

  // Case 2: Merging s1 ('f') and s2 ('i') turns the previously non-exclusive
  // patch {444, 446} into part of the new exclusive patch {74, 77, 444, 446}.
  // Since {444, 446} was non-exclusive prior to the merge, its pre-merge cost
  // is not subtracted, while the post-merge exclusive patch includes it.
  double p_f_or_i = 0.75 + 0.95 - 0.75 * 0.95;
  double expected_delta_f_i = -0.75 * (300 + 75) - 0.95 * (250 + 75) +
                              p_f_or_i * (600 + 75);
  auto r_f_i = CandidateMerge::AssessSegmentMerge(merger, 1, {2}, std::nullopt);
  ASSERT_TRUE(r_f_i.ok()) << r_f_i.status();
  ASSERT_TRUE(r_f_i->has_value());
  EXPECT_NEAR((*r_f_i)->CostDelta(), expected_delta_f_i, 1e-9);
}

namespace {

class HighDefaultPatchSizeCache : public PatchSizeCache {
 public:
  explicit HighDefaultPatchSizeCache(uint32_t default_size)
      : default_size_(default_size) {}

  absl::StatusOr<uint32_t> GetPatchSize(
      const ift::common::GlyphSet& gids) override {
    auto it = patch_sizes_.find(gids);
    if (it != patch_sizes_.end()) {
      return it->second;
    }
    return default_size_;
  }

  void LogBrotliCallCount() const override {}

  void SetPatchSize(const ift::common::GlyphSet& gids, uint32_t size) {
    patch_sizes_[gids] = size;
  }

 private:
  uint32_t default_size_;
  absl::flat_hash_map<ift::common::GlyphSet, uint32_t> patch_sizes_;
};

}  // namespace

TEST_F(CandidateMergeTest,
       TryNextPatchMerge_ExcludesGlyphsThatBecameExclusiveDuringSegmentMerging) {

  // s0 (aacute) and s1 (eacute) share acute accent glyphs via (s0 OR s1).
  // s2 ('f'), s3 ('i'), s4 ('l') form composite ligature patches (s2 AND s3)
  // and (s2 AND s4).
  std::vector<Segment> segments = {
      {{0x00E1}},  // aacute
      {{0x00E9}},  // eacute
      {{'f'}},
      {{'i'}},
      {{'l'}},
  };

  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{0x00E1, 0x00E1}, 90},
      {{0x00E9, 0x00E9}, 90},
      {{'f', 'f'}, 40},
      {{'i', 'i'}, 40},
      {{'l', 'l'}, 40},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  GlyphSet g0 = context->glyph_groupings.ExclusiveGlyphs(0);
  GlyphSet g1 = context->glyph_groupings.ExclusiveGlyphs(1);
  ASSERT_FALSE(g0.empty());
  ASSERT_FALSE(g1.empty());

  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(
      ActivationCondition::or_segments({0, 1}, 0)));
  GlyphSet g_acute = context->glyph_groupings.ConditionsAndGlyphs().at(
      ActivationCondition::or_segments({0, 1}, 0));
  ASSERT_FALSE(g_acute.empty());

  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(
      ActivationCondition::and_segments({2, 3}, 0)));
  GlyphSet g_fi = context->glyph_groupings.ConditionsAndGlyphs().at(
      ActivationCondition::and_segments({2, 3}, 0));
  ASSERT_FALSE(g_fi.empty());

  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(
      ActivationCondition::and_segments({2, 4}, 0)));
  GlyphSet g_fl = context->glyph_groupings.ConditionsAndGlyphs().at(
      ActivationCondition::and_segments({2, 4}, 0));
  ASSERT_FALSE(g_fl.empty());

  auto* size_cache = new HighDefaultPatchSizeCache(/*default_size=*/5000);
  size_cache->SetPatchSize({}, 10);
  for (const auto& [cond, glyphs] :
       context->glyph_groupings.ConditionsAndGlyphs()) {
    size_cache->SetPatchSize(glyphs, 30);
  }

  GlyphSet g01 = g0;
  g01.union_set(g1);
  g01.union_set(g_acute);
  size_cache->SetPatchSize(g01, 40);

  GlyphSet g_fi_fl = g_fi;
  g_fi_fl.union_set(g_fl);
  size_cache->SetPatchSize(g_fi_fl, 30);

  // Make merging s0's post-merge exclusive patch with the composite patches
  // strongly cost-reducing if s0 were ever leaked into TryNextPatchMerge().
  GlyphSet g01_fi = g01;
  g01_fi.union_set(g_fi);
  size_cache->SetPatchSize(g01_fi, 40);
  GlyphSet g01_fl = g01;
  g01_fl.union_set(g_fl);
  size_cache->SetPatchSize(g01_fl, 40);
  GlyphSet g01_fi_fl = g01;
  g01_fi_fl.union_set(g_fi_fl);
  size_cache->SetPatchSize(g01_fi_fl, 40);

  context->patch_size_cache.reset(size_cache);

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)),
      /*network_overhead_cost=*/75,
      /*min_group_size=*/1);
  strategy.SetUsePatchMerges(true);
  strategy.SetOptimizationCutoffFraction(0.0);

  Merger merger = *Merger::New(context, strategy, all, all);

  // Step 1: Merges segments {0, 1} into segment 0.
  auto step1 = merger.TryNextMerge();
  ASSERT_TRUE(step1.ok()) << step1.status();
  ASSERT_TRUE(step1->has_value());
  EXPECT_EQ((*step1)->base_segment, 0u);
  EXPECT_EQ((*step1)->segments, (SegmentSet{0, 1}));
  ASSERT_TRUE(context->ReprocessChanged(**step1).ok());

  // g_acute has now collapsed into the exclusive patch for segment 0.
  EXPECT_EQ(context->glyph_groupings.ExclusiveGlyphs(0), g01);

  // Step 2: Patch merging combines composite ligature patches (s2 AND s3) and
  // (s2 AND s4) into s2 AND (s3 OR s4).
  auto step2 = merger.TryNextMerge();
  ASSERT_TRUE(step2.ok()) << step2.status();
  ASSERT_TRUE(step2->has_value());
  ASSERT_TRUE(context->ReprocessChanged(**step2).ok());

  // Step 3: No further merges remain. The exclusive patch for segment 0 must
  // NOT be merged into any composite patch.
  auto step3 = merger.TryNextMerge();
  ASSERT_TRUE(step3.ok()) << step3.status();
  EXPECT_FALSE(step3->has_value());

  EXPECT_EQ(context->glyph_groupings.ExclusiveGlyphs(0), g01);
  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::exclusive_segment(0, 0)),
            g01);
  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::composite_condition(
                    {SegmentSet{2}, SegmentSet{3, 4}}, 0)),
            g_fi_fl);
}

TEST_F(CandidateMergeTest,
       TryNextPatchMerge_ExcludesConditionSimplifiedToExclusiveDuringPatchMerging) {
  std::vector<Segment> segments = {
      {{'f', 'b'}},
      {{'i', 'd'}},
      {{'l', 'g'}},
      {{0x00F2, 'h'}},  // ograve, 'h'
      {{0x00F9, 'm'}},  // ugrave, 'm'
  };

  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{'f', 'f'}, 90},
      {{'i', 'i'}, 80},
      {{'l', 'l'}, 80},
      {{0x00F2, 0x00F2}, 40},
      {{0x00F9, 0x00F9}, 40},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION,
                                  resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  GlyphSet g0 = context->glyph_groupings.ExclusiveGlyphs(0);
  ASSERT_FALSE(g0.empty());

  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(
      ActivationCondition::and_segments({0, 1}, 0)));
  GlyphSet g_fi = context->glyph_groupings.ConditionsAndGlyphs().at(
      ActivationCondition::and_segments({0, 1}, 0));
  ASSERT_FALSE(g_fi.empty());

  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(
      ActivationCondition::and_segments({0, 2}, 0)));
  GlyphSet g_fl = context->glyph_groupings.ConditionsAndGlyphs().at(
      ActivationCondition::and_segments({0, 2}, 0));
  ASSERT_FALSE(g_fl.empty());

  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(
      ActivationCondition::or_segments({3, 4}, 0)));
  GlyphSet g_grave = context->glyph_groupings.ConditionsAndGlyphs().at(
      ActivationCondition::or_segments({3, 4}, 0));
  ASSERT_FALSE(g_grave.empty());

  auto* size_cache = new HighDefaultPatchSizeCache(/*default_size=*/5000);
  size_cache->SetPatchSize({}, 10);
  for (const auto& [cond, glyphs] :
       context->glyph_groupings.ConditionsAndGlyphs()) {
    size_cache->SetPatchSize(glyphs, 30);
  }

  GlyphSet g_fi_fl = g_fi;
  g_fi_fl.union_set(g_fl);
  size_cache->SetPatchSize(g_fi_fl, 40);

  GlyphSet g0_with_fi_fl = g0;
  g0_with_fi_fl.union_set(g_fi_fl);
  size_cache->SetPatchSize(g0_with_fi_fl, 40);

  // Make merging the simplified exclusive condition if (s0) with (s3 OR s4)
  // strongly cost-reducing if if (s0) were not excluded on subsequent calls.
  GlyphSet g0_with_fi_fl_and_grave = g0_with_fi_fl;
  g0_with_fi_fl_and_grave.union_set(g_grave);
  size_cache->SetPatchSize(g0_with_fi_fl_and_grave, 40);

  context->patch_size_cache.reset(size_cache);

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)),
      /*network_overhead_cost=*/75,
      /*min_group_size=*/1);
  strategy.SetUsePatchMerges(true);
  strategy.SetOptimizationCutoffFraction(0.0);

  Merger merger = *Merger::New(context, strategy, all, all);

  // Step 1: Merges (s0 AND s1) with (s0 AND s2). Under
  // DEP_GRAPH_ONLY_WITH_SIMPLIFICATION, NonCompositeSuperset() simplifies
  // s0 AND (s1 OR s2) to exclusive condition if (s0) then p0.
  auto step1 = merger.TryNextMerge();
  ASSERT_TRUE(step1.ok()) << step1.status();
  ASSERT_TRUE(step1->has_value());
  ASSERT_TRUE(context->ReprocessChanged(**step1).ok());

  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::exclusive_segment(0, 0)),
            g0_with_fi_fl);

  // Step 2: The simplified condition if (s0) is exclusive and must NOT be
  // merged with if ((s3 OR s4)). No further patch merges remain.
  auto step2 = merger.TryNextMerge();
  ASSERT_TRUE(step2.ok()) << step2.status();
  EXPECT_FALSE(step2->has_value());

  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::exclusive_segment(0, 0)),
            g0_with_fi_fl);
  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::or_segments({3, 4}, 0)),
            g_grave);
}

TEST_F(CandidateMergeTest, ComputeCostDelta_InertPairFastPathAndPreCheck) {
  // s0: 'a' -> {69}, s1: 'b' -> {70}, s2: 'c' -> {71} (all inert in Roboto).
  std::vector<Segment> segments = {
      {{'a'}},
      {{'b'}},
      {{'c'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 80}, {{'b', 'b'}, 5}, {{'c', 'c'}, 75}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);
  ASSERT_TRUE(context->InertSegments().contains(0));
  ASSERT_TRUE(context->InertSegments().contains(1));
  ASSERT_TRUE(context->InertSegments().contains(2));

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({70}, 300);
  size_cache->SetPatchSize({71}, 240);
  size_cache->SetPatchSize({69, 71}, 320);
  context->patch_size_cache.reset(size_cache);

  // First evaluation warms the per-segment exclusive patch size cache for s0
  // and s2.
  size_cache->ResetCallCount();
  auto best_case_0_2 =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 2}, std::nullopt);
  ASSERT_TRUE(best_case_0_2.ok()) << best_case_0_2.status();
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 2);

  // Expected best-case merged size for {0, 2}: max(200, 240) + min(200, 240)/2
  // = 240 + 100 = 340.
  double p_0_or_2 = 0.80 + 0.75 - 0.80 * 0.75;
  double expected_best_0_2 =
      -0.80 * (200 + 75) - 0.75 * (240 + 75) + p_0_or_2 * (340 + 75);
  EXPECT_NEAR(*best_case_0_2, expected_best_0_2, 1e-9);

  // Subsequent best-case evaluation of {0, 2} hits the per-segment size cache
  // with zero calls to PatchSizeCache::GetPatchSize.
  size_cache->ResetCallCount();
  auto best_case_0_2_cached =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 2}, std::nullopt);
  ASSERT_TRUE(best_case_0_2_cached.ok()) << best_case_0_2_cached.status();
  EXPECT_EQ(*best_case_0_2_cached, *best_case_0_2);
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 0);

  // Evaluating {0, 1} with delta_to_beat = 0.0: s0 (p=0.80, size=200) and
  // s1 (p=0.05, size=300) has best-case merged size 300 + 100 = 400. Even at
  // the lower-bound probability max(0.80, 0.05) = 0.80, the delta is
  // 0.80*(400+75) - 0.80*(200+75) - 0.05*(300+75) = 160 - 18.75 = +141.25 > 0,
  // so the O(1) pre-check cancels immediately.
  auto cancelled_precheck =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, 0.0);
  EXPECT_TRUE(absl::IsCancelled(cancelled_precheck.status()));

  // Exact evaluation of {0, 2} via the inert fast-path.
  auto exact_0_2 =
      CandidateMerge::ComputeCostDelta<false>(merger, {0, 2}, std::nullopt);
  ASSERT_TRUE(exact_0_2.ok()) << exact_0_2.status();
  double expected_exact_0_2 =
      -0.80 * (200 + 75) - 0.75 * (240 + 75) + p_0_or_2 * (320 + 75);
  EXPECT_NEAR(*exact_0_2, expected_exact_0_2, 1e-9);

  // Boundary check: 1 ULP below exact_0_2 does not cancel early.
  auto boundary_0_2 = CandidateMerge::ComputeCostDelta<false>(
      merger, {0, 2}, std::nextafter(*exact_0_2, -INFINITY));
  ASSERT_TRUE(boundary_0_2.ok()) << boundary_0_2.status();
  EXPECT_EQ(*boundary_0_2, *exact_0_2);

  // Applying the inert merge of {0, 2} invalidates s0's cached metadata while
  // keeping s1's cached exclusive patch size intact.
  auto candidate =
      CandidateMerge::AssessSegmentMerge(merger, 0, {2}, std::nullopt);
  ASSERT_TRUE(candidate.ok()) << candidate.status();
  ASSERT_TRUE(candidate->has_value());
  auto applied = (*candidate)->Apply(merger);
  ASSERT_TRUE(applied.ok()) << applied.status();
  ASSERT_TRUE(context->ReprocessChanged(*applied).ok());

  size_cache->ResetCallCount();
  EXPECT_EQ(*merger.ExclusivePatchSize(1), 300u);
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 0);
  EXPECT_EQ(*merger.ExclusivePatchSize(0), 320u);
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 1);
  EXPECT_NEAR(*merger.AggregateProbability(0), p_0_or_2, 1e-9);
}

TEST_F(CandidateMergeTest,
       ComputeCostDelta_InertPairFastPath_UnicodeRangeMode) {
  std::vector<Segment> segments = {
      {{'a'}},  // gid 69
      {{'c'}},  // gid 71
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 80}, {{'c', 'c'}, 75}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver,
                                  ift::config::UNICODE_RANGE);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver, ift::config::UNICODE_RANGE);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({}, 100);
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({71}, 240);
  size_cache->SetPatchSize({69, 71}, 320);
  context->patch_size_cache.reset(size_cache);

  // In UNICODE_RANGE mode, base_overhead = 100 is subtracted before computing
  // incremental sizes: inc_0 = 200 - 100 = 100, inc_1 = 240 - 100 = 140,
  // extra = min(100, 140) * 0.5 = 50, so best-case merged size = 240 + 50 = 290.
  double p_0_or_1 = 0.80 + 0.75 - 0.80 * 0.75;
  double expected_best =
      -0.80 * (200 + 75) - 0.75 * (240 + 75) + p_0_or_1 * (290 + 75);
  auto best_delta =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(best_delta.ok()) << best_delta.status();
  EXPECT_NEAR(*best_delta, expected_best, 1e-9);

  double expected_exact =
      -0.80 * (200 + 75) - 0.75 * (240 + 75) + p_0_or_1 * (320 + 75);
  auto exact_delta =
      CandidateMerge::ComputeCostDelta<false>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(exact_delta.ok()) << exact_delta.status();
  EXPECT_NEAR(*exact_delta, expected_exact, 1e-9);
}

TEST_F(CandidateMergeTest, AllPairsMerging_AvoidsSingleBaseGreedyTrap) {
  // s0 ('a', gid 69) has a marginally negative merge with s1 ('b', gid 70)
  // (delta = -4.0), whereas s1 ('b', gid 70) and s2 ('c', gid 71) have a much
  // stronger negative merge (delta = -201.25).
  std::vector<Segment> segments = {
      {{'a'}},
      {{'b'}},
      {{'c'}},
  };
  std::vector<std::pair<Segment, double>> probabilities = {
      {{{'a'}}, 0.90},
      {{{'b'}}, 0.80},
      {{{'c'}}, 0.79},
      {{{'a', 'b'}}, 0.90},
      {{{'b', 'c'}}, 0.80},
      {{{'a', 'c'}}, 0.99},
      {{{'a', 'b', 'c'}}, 0.99},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  auto* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({70}, 200);
  size_cache->SetPatchSize({71}, 200);
  size_cache->SetPatchSize({69, 70}, 440);
  size_cache->SetPatchSize({70, 71}, 220);
  size_cache->SetPatchSize({69, 71}, 450);
  size_cache->SetPatchSize({69, 70, 71}, 650);
  context->patch_size_cache.reset(size_cache);

  auto calc = std::make_shared<MockProbabilityCalculator>(probabilities);
  Merger merger = *Merger::New(
      context, MergeStrategy::CostBased(ProbabilityProfile(calc), 75, 1), all,
      all);

  while (true) {
    auto modified = merger.TryNextMerge();
    ASSERT_TRUE(modified.ok()) << modified.status();
    if (!modified->has_value()) {
      break;
    }
    ASSERT_TRUE(context->ReprocessChanged(**modified).ok());
  }

  std::vector<SubsetDefinition> result;
  for (const auto& seg : context->SegmentationInfo().Segments()) {
    result.push_back(seg.Definition());
  }

  // All-pairs mode merges {1, 2} first and leaves s0 separate.
  std::vector<SubsetDefinition> expected_all_pairs = {
      {'a'},
      {'b', 'c'},
      {},
  };
  EXPECT_EQ(result, expected_all_pairs);
}

TEST_F(CandidateMergeTest,
       AllPairsMerging_Phase2DoesNotResumePhase1AfterForcedMerge) {
  std::vector<Segment> segments = {
      {{'a'}},
      {{'b'}},
      {{'c', 'd'}},
  };
  std::vector<std::pair<Segment, double>> probabilities = {
      {{{'a'}}, 0.80},
      {{{'b'}}, 0.50},
      {{{'c', 'd'}}, 0.75},
      {{{'a', 'b'}}, 0.80},
      {{{'a', 'c', 'd'}}, 0.95},
      {{{'b', 'c', 'd'}}, 0.95},
      {{{'a', 'b', 'c', 'd'}}, 0.80},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  auto* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({70}, 200);
  size_cache->SetPatchSize({71, 72}, 240);
  size_cache->SetPatchSize({69, 70}, 380);
  size_cache->SetPatchSize({69, 71, 72}, 450);
  size_cache->SetPatchSize({70, 71, 72}, 450);
  size_cache->SetPatchSize({69, 70, 71, 72}, 400);
  context->patch_size_cache.reset(size_cache);

  auto calc = std::make_shared<MockProbabilityCalculator>(probabilities);
  Merger merger = *Merger::New(
      context, MergeStrategy::CostBased(ProbabilityProfile(calc), 75, 2), all,
      all);

  // Step 1: Phase 1 finds no negative merges; Phase 2 forces {0, 1}.
  auto step1 = merger.TryNextMerge();
  ASSERT_TRUE(step1.ok()) << step1.status();
  ASSERT_TRUE(step1->has_value());
  EXPECT_EQ((*step1)->base_segment, 0u);
  EXPECT_EQ((*step1)->segments, (SegmentSet{0, 1}));
  ASSERT_TRUE(context->ReprocessChanged(**step1).ok());

  // Step 2: Phase 1 does not resume during Phase 2 on dirty segment 0. Since
  // both s0 and s2 now meet min_group_size = 2, no further merges are performed.
  auto step2 = merger.TryNextMerge();
  ASSERT_TRUE(step2.ok()) << step2.status();
  EXPECT_FALSE(step2->has_value());
}

TEST_F(CandidateMergeTest,
       AllPairsMerging_Phase2UsesAllPairsProbabilityOrdering) {
  // Initial probabilities are descending:
  // s0 ('a', 0.88), s1 ('b', 0.50), s2 ('c', 0.001), s3 ('d', 0.48),
  // s4 ('e', 0.48).
  // In Phase 1, {3, 4} merges into s3 with P({'d', 'e'}) = 0.66 > P(s1) = 0.50.
  // In Phase 2 (min_group_size = 2), CollectExclusiveCandidateMerges iterates
  // using AllPairsMerger's probability order (s3 at 0.66, then s1 at 0.50,
  // then s2 at 0.001) rather than segment-index order:
  // - s3 (0.66) is evaluated before s1 (0.50), so on an equal positive cost
  //   delta (+1.54), s3 is selected over s1.
  // - s2 (0.001) is visited after s3 and s1 and breaks early on
  //   inert_threshold (0.0065).
  std::vector<Segment> segments = {
      {{'a'}},
      {{'b'}},
      {{'c'}},
      {{'d'}},
      {{'e'}},
  };
  std::vector<std::pair<Segment, double>> probabilities = {
      {{{'a'}}, 0.88},
      {{{'b'}}, 0.50},
      {{{'c'}}, 0.001},
      {{{'d'}}, 0.48},
      {{{'e'}}, 0.48},
      {{{'d', 'e'}}, 0.66},
      {{{'a', 'b'}}, 0.88},
      {{{'a', 'c'}}, 0.88},
      {{{'a', 'd'}}, 0.88},
      {{{'a', 'e'}}, 0.88},
      {{{'a', 'd', 'e'}}, 0.88},
      {{{'b', 'c'}}, 0.501},
      {{{'b', 'd'}}, 0.80},
      {{{'b', 'e'}}, 0.80},
      {{{'b', 'd', 'e'}}, 0.85},
      {{{'c', 'd'}}, 0.481},
      {{{'c', 'e'}}, 0.481},
      {{{'c', 'd', 'e'}}, 0.661},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  // Glyphs: 'a'=69, 'b'=70, 'c'=71, 'd'=72, 'e'=73.
  auto* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69}, 500);
  size_cache->SetPatchSize({70}, 200);
  size_cache->SetPatchSize({71}, 200);
  size_cache->SetPatchSize({72}, 200);
  size_cache->SetPatchSize({73}, 200);
  // {3, 4} has negative best-case and exact cost delta in Phase 1:
  // best-case: 0.66 * (300 + 75) - 2 * 0.48 * (200 + 75) = 247.5 - 264.0 = -16.5.
  // exact: 0.66 * (200 + 75) - 264.0 = 181.5 - 264.0 = -82.5.
  size_cache->SetPatchSize({72, 73}, 200);
  // In Phase 2 for s0 (cost = 0.88 * 575 = 506.0):
  // Both {0, 1} and {0, 3} have the exact same positive cost delta (+1.54):
  // - With s3={'d', 'e'} (cost = 0.66 * 275 = 181.5):
  //   size({69, 72, 73}) = 708 -> 0.88 * 783 - 506.0 - 181.5 = 689.04 - 687.5 = +1.54.
  // - With s1={'b'} (cost = 0.50 * 275 = 137.5):
  //   size({69, 70}) = 658 -> 0.88 * 733 - 506.0 - 137.5 = 645.04 - 643.5 = +1.54.
  // Because s3 (0.66) precedes s1 (0.50) in AllPairsMerger's probability order,
  // s3 is evaluated first and wins the tie.
  size_cache->SetPatchSize({69, 72, 73}, 708);
  size_cache->SetPatchSize({69, 70}, 658);
  size_cache->SetPatchSize({69, 72}, 700);
  size_cache->SetPatchSize({69, 73}, 700);
  size_cache->SetPatchSize({70, 72}, 400);
  size_cache->SetPatchSize({70, 73}, 400);
  size_cache->SetPatchSize({70, 72, 73}, 400);
  context->patch_size_cache.reset(size_cache);

  auto calc = std::make_shared<MockProbabilityCalculator>(probabilities);
  Merger merger = *Merger::New(
      context, MergeStrategy::CostBased(ProbabilityProfile(calc), 75, 2), all,
      all);

  // Step 1 (Phase 1): {3, 4} merges into s3.
  auto step1 = merger.TryNextMerge();
  ASSERT_TRUE(step1.ok()) << step1.status();
  ASSERT_TRUE(step1->has_value());
  EXPECT_EQ((*step1)->base_segment, 3u);
  EXPECT_EQ((*step1)->segments, (SegmentSet{3, 4}));
  ASSERT_TRUE(context->ReprocessChanged(**step1).ok());

  // Step 2 (Phase 2): s0 merges with s3 (evaluated before s1 due to higher
  // post-merge probability, and breaking before s2 on inert_threshold).
  auto step2 = merger.TryNextMerge();
  ASSERT_TRUE(step2.ok()) << step2.status();
  ASSERT_TRUE(step2->has_value());
  EXPECT_EQ((*step2)->base_segment, 0u);
  EXPECT_EQ((*step2)->segments, (SegmentSet{0, 3}));
}

TEST_F(CandidateMergeTest, AllPairsMerging_ByteNormalization) {
  // Set up three independent candidate merges with different pre-merge byte
  // footprints (network overhead = 75, P = 0.50):
  // - {0, 1, 2} (aacute, eacute, cacute sharing acute component):
  //   1400 pre-merge bytes (400 + 400 + 400 + 200),
  //   exact delta = -90.0 -> normalized: -0.0643
  // - {3, 4} ('d', 'b'):
  //   800 pre-merge bytes (600 + 200),
  //   exact delta = -68.0 -> normalized: -0.0850
  // - {5, 6} ('p', 'q'):
  //   400 pre-merge bytes (200 + 200),
  //   exact delta = -62.0 -> normalized: -0.1550
  std::vector<Segment> segments = {
      {{0x00E1}},  // s0: aacute
      {{0x00E9}},  // s1: eacute
      {{0x0107}},  // s2: cacute
      {{'d'}},     // s3
      {{'b'}},     // s4
      {{'p'}},     // s5
      {{'q'}},     // s6
  };

  std::vector<std::pair<Segment, double>> probs = {
      {{{0x00E1}}, 0.50},
      {{{0x00E9}}, 0.50},
      {{{0x0107}}, 0.50},
      {{{'d'}}, 0.50},
      {{{'b'}}, 0.50},
      {{{'p'}}, 0.50},
      {{{'q'}}, 0.50},
      {{{0x00E1, 0x00E9, 0x0107}}, 0.50},
      {{{'d', 'b'}}, 0.50},
      {{{'p', 'q'}}, 0.50},
  };
  // Default all other merged combinations to probability 1.0 so their
  // best-case cost deltas are strictly positive and never queued.
  for (uint32_t mask = 1; mask < (1u << segments.size()); ++mask) {
    SubsetDefinition def;
    for (size_t i = 0; i < segments.size(); ++i) {
      if (mask & (1u << i)) {
        def.Union(segments[i].Definition());
      }
    }
    probs.push_back({Segment(def), 1.0});
  }

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  const auto& groupings = context->glyph_groupings;
  GlyphSet g0 = groupings.ExclusiveGlyphs(0);
  GlyphSet g1 = groupings.ExclusiveGlyphs(1);
  GlyphSet g2 = groupings.ExclusiveGlyphs(2);
  GlyphSet g3 = groupings.ExclusiveGlyphs(3);
  GlyphSet g4 = groupings.ExclusiveGlyphs(4);
  GlyphSet g5 = groupings.ExclusiveGlyphs(5);
  GlyphSet g6 = groupings.ExclusiveGlyphs(6);
  GlyphSet g_acute = groupings.ConditionsAndGlyphs().at(
      ActivationCondition::or_segments({0, 1, 2}, 0));

  GlyphSet g012 = g0;
  g012.union_set(g1);
  g012.union_set(g2);
  g012.union_set(g_acute);
  GlyphSet g34 = g3;
  g34.union_set(g4);
  GlyphSet g56 = g5;
  g56.union_set(g6);

  auto* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize(g0, 325);
  size_cache->SetPatchSize(g1, 325);
  size_cache->SetPatchSize(g2, 325);
  size_cache->SetPatchSize(g_acute, 125);
  size_cache->SetPatchSize(g012, 1145);

  size_cache->SetPatchSize(g3, 525);
  size_cache->SetPatchSize(g4, 125);
  size_cache->SetPatchSize(g34, 589);

  size_cache->SetPatchSize(g5, 125);
  size_cache->SetPatchSize(g6, 125);
  size_cache->SetPatchSize(g56, 201);
  context->patch_size_cache.reset(size_cache);

  MergeStrategy strategy = MergeStrategy::CostBased(
      ProbabilityProfile(std::make_shared<MockProbabilityCalculator>(probs)),
      75, 1);

  Merger merger = *Merger::New(context, strategy, all, all);
  std::vector<SegmentSet> merge_order;
  while (true) {
    auto modified = merger.TryNextMerge();
    ASSERT_TRUE(modified.ok()) << modified.status();
    if (!modified->has_value()) {
      break;
    }
    merge_order.push_back((*modified)->segments);
    ASSERT_TRUE(context->ReprocessChanged(**modified).ok());
  }

  std::vector<SegmentSet> expected_byte = {
      SegmentSet{5, 6},
      SegmentSet{3, 4},
      SegmentSet{0, 1, 2},
  };
  EXPECT_EQ(merge_order, expected_byte);
}

TEST_F(CandidateMergeTest, ComputeCostDelta_BestCaseSkipsUnchangedGlyphSetConditions) {
  // s0: 'a' -> {69}
  // s1: 'f' -> {74}
  // s2: 'i' -> {77}
  // s1 AND s2: 'f' + 'i' ligature -> {444, 446}
  std::vector<Segment> segments = {
      {{'a'}},
      {{'f'}},
      {{'i'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 50}, {{'f', 'f'}, 75}, {{'i', 'i'}, 95}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({69}, 200);
  size_cache->SetPatchSize({74}, 300);
  size_cache->SetPatchSize({444, 446}, 150);
  context->patch_size_cache.reset(size_cache);

  // When merging {0, 1} ('a' and 'f'):
  // - {s0} and {s1} merge into {s0} (glyph sets change, source_count == 2).
  // - (s1 AND s2) maps to (s0 AND s2). Its glyph set {444, 446} is unchanged.
  // In best-case mode, the delta contribution for (s1 AND s2) is treated as 0,
  // and its patch size {444, 446} is never queried.
  size_cache->ResetCallCount();
  auto best_case_delta =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(best_case_delta.ok()) << best_case_delta.status();

  // Only the two merging exclusive patches {69} and {74} are queried for size.
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 2);

  // Expected best-case delta: only reflects {69} and {74} merging into {s0}.
  double p_a_or_f = 0.50 + 0.75 - 0.50 * 0.75;
  // combined_incremental = (200 - 0) + (300 - 0) = 500, largest = 300.
  // extra = max((500 - 300) * 0.5, 6) = 100.
  // merged_size = 300 + 100 = 400.
  double expected_delta = -0.50 * (200 + 75) - 0.75 * (300 + 75) +
                          p_a_or_f * (400 + 75);
  EXPECT_NEAR(*best_case_delta, expected_delta, 1e-9);
}

TEST_F(CandidateMergeTest, ComputeCostDelta_SkipsUnchangedEffectiveConditions) {
  // s0: aacute (0x00E1)
  // s1: eacute (0x00E9)
  // s2: cacute (0x0107)
  // All three share the acute accent glyphs {117, 169} via (s0 OR s1 OR s2).
  // Because they have composite conditions, s0, s1, s2 are NOT inert.
  std::vector<Segment> segments = {
      {{0x00E1}},
      {{0x00E9}},
      {{0x0107}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{0x00E1, 0x00E1}, 50},
      {{0x00E9, 0x00E9}, 75},
      {{0x0107, 0x0107}, 95}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);
  ASSERT_FALSE(context->InertSegments().contains(0));
  ASSERT_FALSE(context->InertSegments().contains(1));

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  const auto& groupings = context->glyph_groupings;
  GlyphSet g0 = groupings.ExclusiveGlyphs(0);
  GlyphSet g1 = groupings.ExclusiveGlyphs(1);
  GlyphSet g01 = g0;
  g01.union_set(g1);
  GlyphSet g_acute = groupings.ConditionsAndGlyphs().at(
      ActivationCondition::or_segments({0, 1, 2}, 0));

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize(g0, 200);
  size_cache->SetPatchSize(g1, 300);
  size_cache->SetPatchSize(g01, 450);
  size_cache->SetPatchSize(g_acute, 500);  // Unchanged condition patch
  context->patch_size_cache.reset(size_cache);

  // When merging {0, 1}:
  // (s0 OR s1 OR s2) has {0, 1} as a subset of its intersecting subgroup, so
  // IsUnchangedByMerge({0, 1}) is true, and its glyph set g_acute does not
  // change. Its cost delta is 0 in both best-case and exact mode, and g_acute's
  // patch size is never queried.
  size_cache->ResetCallCount();
  auto best_delta =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(best_delta.ok()) << best_delta.status();
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 2);  // only g0 and g1

  double p_0_or_1 = 0.50 + 0.75 - 0.50 * 0.75;
  // best-case merged size: 300 + max((500 - 300) * 0.5, 6) = 400.
  double expected_best =
      -0.50 * (200 + 75) - 0.75 * (300 + 75) + p_0_or_1 * (400 + 75);
  EXPECT_NEAR(*best_delta, expected_best, 1e-9);

  size_cache->ResetCallCount();
  auto exact_delta =
      CandidateMerge::ComputeCostDelta<false>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(exact_delta.ok()) << exact_delta.status();
  // In exact mode: g0, g1, and g01 are queried; g_acute is NOT.
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 3);

  double expected_exact =
      -0.50 * (200 + 75) - 0.75 * (300 + 75) + p_0_or_1 * (450 + 75);
  EXPECT_NEAR(*exact_delta, expected_exact, 1e-9);
}

TEST_F(CandidateMergeTest,
       ComputeCostDelta_EvaluatesWhenUnchangedEffectiveConditionCollides) {
  // s0: aacute (0x00E1)
  // s1: eacute (0x00E9)
  // s2: cacute (0x0107)
  std::vector<Segment> segments = {
      {{0x00E1}},
      {{0x00E9}},
      {{0x0107}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100},
      {{0x00E1, 0x00E1}, 50},
      {{0x00E9, 0x00E9}, 75},
      {{0x0107, 0x0107}, 95}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      all, all);

  const auto& groupings = context->glyph_groupings;
  GlyphSet g0 = groupings.ExclusiveGlyphs(0);
  GlyphSet g1 = groupings.ExclusiveGlyphs(1);
  GlyphSet g01 = g0;
  g01.union_set(g1);
  GlyphSet g_acute = groupings.ConditionsAndGlyphs().at(
      ActivationCondition::or_segments({0, 1, 2}, 0));

  glyph_id_t gid_d = 72;  // in (s0 OR s2)
  context->glyph_condition_set.AddOrCondition(gid_d, 0);
  context->glyph_condition_set.AddOrCondition(gid_d, 2);

  auto sc = context->glyph_groupings.GroupGlyphs(context->SegmentationInfo(),
                                                 context->glyph_condition_set,
                                                 {gid_d}, {0, 2});
  ASSERT_TRUE(sc.ok()) << sc;

  GlyphSet g_acute_and_d = g_acute;
  g_acute_and_d.insert(gid_d);

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize(g0, 200);
  size_cache->SetPatchSize(g1, 300);
  size_cache->SetPatchSize(g01, 450);
  size_cache->SetPatchSize(g_acute, 100);
  size_cache->SetPatchSize({gid_d}, 150);
  size_cache->SetPatchSize(g_acute_and_d, 220);
  context->patch_size_cache.reset(size_cache);

  // When merging {0, 1}:
  // Even though (s0 OR s1 OR s2) individually has an unchanged effective
  // condition, it merges into (s0 OR s2) where (s0 OR s2) already exists!
  // So their glyph set becomes g_acute U {gid_d}. Both patches must be evaluated.
  auto exact_delta =
      CandidateMerge::ComputeCostDelta<false>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(exact_delta.ok()) << exact_delta.status();

  double p_0_or_1 = 0.50 + 0.75 - 0.50 * 0.75;
  double p_0_or_2 = 0.50 + 0.95 - 0.50 * 0.95;
  double p_0_or_1_or_2 = 1.0 - (1.0 - 0.50) * (1.0 - 0.75) * (1.0 - 0.95);
  // Note that (s0 OR s1 OR s2) and (s0 OR s2) both have their old costs
  // subtracted, and their combined patch g_acute U {gid_d} at post-merge
  // condition (s0 OR s2) added. Since segment 0 post-merge represents {0, 1},
  // the post-merge probability of (s0 OR s2) is P((s0 OR s1) OR s2) = p_0_or_1_or_2.
  double expected_exact =
      -0.50 * (200 + 75) - 0.75 * (300 + 75) + p_0_or_1 * (450 + 75)
      - p_0_or_1_or_2 * (100 + 75) - p_0_or_2 * (150 + 75)
      + p_0_or_1_or_2 * (220 + 75);
  EXPECT_NEAR(*exact_delta, expected_exact, 1e-9);
}

TEST_F(CandidateMergeTest,
       ComputeCostDelta_BestCaseInertPair_NonMonotoneBigramLowerBoundNotFalselyCancelled) {
  // Realizable 20-outcome distribution with d == e:
  // {a,b,c} has [0.75, 0.90] (Value = 0.825, monotone min = 0.65), {d,e} has
  // [0.45, 0.45], and {a,b,c,d,e} has [0.65, 0.75] (Value = 0.70).
  // Early rejection in ComputeInertPairCostDelta<true> must use the monotone
  // min (0.65) rather than {a,b,c}.Min() (0.75).
  std::vector<Segment> segments = {
      {{'a', 'b', 'c'}},
      {{'d', 'e'}},
  };
  SegmentSet all{0, 1};

  UnicodeFrequencies frequencies{
      {{'z', 'z'}, 20}, {{'a', 'a'}, 8}, {{'b', 'b'}, 8}, {{'c', 'c'}, 8},
      {{'d', 'd'}, 9},  {{'e', 'e'}, 9}, {{'a', 'b'}, 3}, {{'a', 'c'}, 3},
      {{'b', 'c'}, 3},  {{'a', 'd'}, 6}, {{'b', 'd'}, 6}, {{'c', 'd'}, 6},
      {{'a', 'e'}, 6},  {{'b', 'e'}, 6}, {{'c', 'e'}, 6}, {{'d', 'e'}, 9},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);
  ASSERT_TRUE(context->InertSegments().contains(0));
  ASSERT_TRUE(context->InertSegments().contains(1));

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Bigram(std::move(frequencies)), 75, 4),
      all, all);

  const auto& groupings = context->glyph_groupings;
  ASSERT_FALSE(groupings.ExclusiveGlyphs(0).empty());
  ASSERT_FALSE(groupings.ExclusiveGlyphs(1).empty());

  MockPatchSizeCache* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize(groupings.ExclusiveGlyphs(0), 200);
  size_cache->SetPatchSize(groupings.ExclusiveGlyphs(1), 200);
  context->patch_size_cache.reset(size_cache);

  EXPECT_NEAR(*merger.AggregateProbability(0), 0.825, 1e-12);
  EXPECT_NEAR(*merger.MinAggregateProbability(0), 0.65, 1e-12);
  EXPECT_NEAR(*merger.AggregateProbability(1), 0.45, 1e-12);
  EXPECT_NEAR(*merger.MinAggregateProbability(1), 0.45, 1e-12);

  // Best-case merged size = 200 + 0.5 * 200 = 300 (+ 75 overhead = 375).
  // Actual best-case delta:
  //   -(0.825 + 0.45) * 275 + 0.70 * 375 = -350.625 + 262.5 = -88.125.
  auto unpruned_delta =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(unpruned_delta.ok()) << unpruned_delta.status();
  EXPECT_NEAR(*unpruned_delta, -88.125, 1e-9);

  // With the old non-monotone 0.75 min bound, the pre-filter predicted
  // -350.625 + 0.75 * 375 = -69.375 > -80.0 and would have falsely cancelled.
  auto not_cancelled =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, -80.0);
  ASSERT_TRUE(not_cancelled.ok()) << not_cancelled.status();
  EXPECT_NEAR(*not_cancelled, -88.125, 1e-9);

  // Monotone min bound (0.65) predicts -350.625 + 0.65 * 375 = -106.875,
  // which still prunes cleanly when delta_to_beat = -120.0.
  auto cancelled =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, -120.0);
  EXPECT_TRUE(absl::IsCancelled(cancelled.status()));
}

TEST_F(CandidateMergeTest, MergerNew_ValidationAndContextLifetime) {
  auto null_context_merger =
      Merger::New(nullptr, MergeStrategy::Heuristic(100), {}, {});
  EXPECT_TRUE(absl::IsInvalidArgument(null_context_merger.status()));

  std::vector<Segment> segments = {{{'a'}}, {{'b'}}};
  UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 60}, {{'b', 'b'}, 40}};

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  auto merger_or = Merger::New(
      context,
      MergeStrategy::CostBased(
          *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 4),
      SegmentSet{0, 1}, SegmentSet{0, 1});
  ASSERT_TRUE(merger_or.ok()) << merger_or.status();
  Merger merger = std::move(*merger_or);

  context.reset();
  EXPECT_EQ(merger.Context().SegmentationInfo().Segments().size(), 2u);
  EXPECT_NEAR(*merger.AggregateProbability(0), 0.6, 1e-12);
}

TEST_F(CandidateMergeTest, AssessPatchMerge_SharedOutOfScopeClauses) {
  // 1. In DEP_GRAPH_ONLY mode, conditions within inscope = {0, 1, 2} that share
  // identical out-of-scope clauses are allowed to patch-merge, while
  // mismatched out-of-scope clauses or conditions without an in-scope clause
  // are rejected.
  {
    std::vector<Segment> segments = {
        {{'A'}}, {{'B'}}, {{'C'}}, {{'D'}}, {{'E'}},
    };

    std::vector<std::pair<Segment, double>> probs = {
        {{{'A'}}, 0.90}, {{{'B'}}, 0.85}, {{{'C'}}, 0.50},
        {{{'D'}}, 0.80}, {{{'E'}}, 0.70}, {{{'A', 'B'}}, 0.92},
    };

    SegmentSet inscope{0, 1, 2};
    ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
        segmenter.brotli_quality(),
        segmenter.init_font_merging_brotli_quality(), resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = *context_or;

    Merger merger = *Merger::New(
        context,
        MergeStrategy::CostBased(
            ProbabilityProfile(
                std::make_shared<MockProbabilityCalculator>(probs)),
            75, 1),
        inscope, inscope);

    // Manually wire distinct conditions onto unused glyphs (ASCII 'f'..'j').
    glyph_id_t gid_f = *FontHelper::GetNominalGlyph(roboto.get(), 'f');
    glyph_id_t gid_g = *FontHelper::GetNominalGlyph(roboto.get(), 'g');
    glyph_id_t gid_h = *FontHelper::GetNominalGlyph(roboto.get(), 'h');
    glyph_id_t gid_i = *FontHelper::GetNominalGlyph(roboto.get(), 'i');
    glyph_id_t gid_j = *FontHelper::GetNominalGlyph(roboto.get(), 'j');
    glyph_id_t gid_k = *FontHelper::GetNominalGlyph(roboto.get(), 'k');
    glyph_id_t gid_l = *FontHelper::GetNominalGlyph(roboto.get(), 'l');

    // (s0 AND s3)
    context->glyph_condition_set.AddAndCondition(gid_f, 0);
    context->glyph_condition_set.AddAndCondition(gid_f, 3);
    // (s1 AND s3)
    context->glyph_condition_set.AddAndCondition(gid_g, 1);
    context->glyph_condition_set.AddAndCondition(gid_g, 3);
    // (s1 AND s4)
    context->glyph_condition_set.AddAndCondition(gid_h, 1);
    context->glyph_condition_set.AddAndCondition(gid_h, 4);
    // (s1 OR s2)
    context->glyph_condition_set.AddOrCondition(gid_i, 1);
    context->glyph_condition_set.AddOrCondition(gid_i, 2);
    // (s0 OR s3)
    context->glyph_condition_set.AddOrCondition(gid_j, 0);
    context->glyph_condition_set.AddOrCondition(gid_j, 3);
    // (s1 OR s3)
    context->glyph_condition_set.AddOrCondition(gid_k, 1);
    context->glyph_condition_set.AddOrCondition(gid_k, 3);
    // Exclusive s2 (used to populate gid_l only if needed; check groupings).
    context->glyph_condition_set.AddAndCondition(gid_l, 2);

    auto sc = context->glyph_groupings.GroupGlyphs(
        context->SegmentationInfo(), context->glyph_condition_set,
        {gid_f, gid_g, gid_h, gid_i, gid_j, gid_k, gid_l}, {0, 1, 2, 3, 4});
    ASSERT_TRUE(sc.ok()) << sc;

    MockPatchSizeCache* size_cache = new MockPatchSizeCache();
    size_cache->SetPatchSize({gid_f}, 200);
    size_cache->SetPatchSize({gid_g}, 200);
    size_cache->SetPatchSize({gid_f, gid_g}, 300);
    context->patch_size_cache.reset(size_cache);

    ActivationCondition s0_and_s3 =
        ActivationCondition::and_segments({0, 3}, 0);
    ActivationCondition s1_and_s3 =
        ActivationCondition::and_segments({1, 3}, 0);
    ActivationCondition s1_and_s4 =
        ActivationCondition::and_segments({1, 4}, 0);
    ActivationCondition s1_or_s2 = ActivationCondition::or_segments({1, 2}, 0);
    ActivationCondition s0_or_s3 = ActivationCondition::or_segments({0, 3}, 0);
    ActivationCondition s1_or_s3 = ActivationCondition::or_segments({1, 3}, 0);

    // Allowed: (s0 AND s3) + (s1 AND s3) -> ((s0 OR s1) AND s3).
    auto ok_merge = CandidateMerge::AssessPatchMerge(merger, s0_and_s3,
                                                     s1_and_s3, std::nullopt);
    ASSERT_TRUE(ok_merge.ok()) << ok_merge.status();
    ASSERT_TRUE(ok_merge->has_value());
    double expected_delta = -(0.90 * 0.80) * (200 + 75) -
                            (0.85 * 0.80) * (200 + 75) +
                            (0.92 * 0.80) * (300 + 75);
    EXPECT_NEAR((*ok_merge)->CostDelta(), expected_delta, 1e-9);

    // Rejected: mismatched out-of-scope clauses (s0 AND s3) vs (s1 AND s4).
    auto mismatch_oos = CandidateMerge::AssessPatchMerge(
        merger, s0_and_s3, s1_and_s4, std::nullopt);
    ASSERT_TRUE(mismatch_oos.ok()) << mismatch_oos.status();
    EXPECT_FALSE(mismatch_oos->has_value());

    // Rejected: asymmetric out-of-scope clause (s0 AND s3) vs (s1 OR s2).
    auto asymmetric_oos = CandidateMerge::AssessPatchMerge(
        merger, s0_and_s3, s1_or_s2, std::nullopt);
    ASSERT_TRUE(asymmetric_oos.ok()) << asymmetric_oos.status();
    EXPECT_FALSE(asymmetric_oos->has_value());

    // Rejected: no in-scope clause in either condition (s0 OR s3) vs (s1 OR
    // s3).
    auto no_inscope_clause = CandidateMerge::AssessPatchMerge(
        merger, s0_or_s3, s1_or_s3, std::nullopt);
    ASSERT_TRUE(no_inscope_clause.ok()) << no_inscope_clause.status();
    EXPECT_FALSE(no_inscope_clause->has_value());
  }

  // 2. In DEP_GRAPH_ONLY_WITH_SIMPLIFICATION mode, if NonCompositeSuperset()
  // drops the in-scope clause when simplifying ((s0 OR s1) AND s2) to if (s2),
  // AssessPatchMerge rejects the candidate.
  {
    std::vector<Segment> segments = {
        {{'A'}},
        {{'B'}},
        {{'C'}},
    };
    std::vector<std::pair<Segment, double>> probs = {
        {{{'A'}}, 0.90},
        {{{'B'}}, 0.85},
        {{{'C'}}, 0.50},
        {{{'A', 'B'}}, 0.92},
    };
    SegmentSet inscope{0, 1};

    ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY_WITH_SIMPLIFICATION,
                                    resolver);
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
        segmenter.brotli_quality(),
        segmenter.init_font_merging_brotli_quality(), resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = *context_or;

    Merger merger = *Merger::New(
        context,
        MergeStrategy::CostBased(
            ProbabilityProfile(
                std::make_shared<MockProbabilityCalculator>(probs)),
            75, 1),
        inscope, inscope);

    glyph_id_t gid_f = *FontHelper::GetNominalGlyph(roboto.get(), 'f');
    glyph_id_t gid_g = *FontHelper::GetNominalGlyph(roboto.get(), 'g');
    context->glyph_condition_set.AddAndCondition(gid_f, 0);
    context->glyph_condition_set.AddAndCondition(gid_f, 2);
    context->glyph_condition_set.AddAndCondition(gid_g, 1);
    context->glyph_condition_set.AddAndCondition(gid_g, 2);

    auto sc = context->glyph_groupings.GroupGlyphs(context->SegmentationInfo(),
                                                   context->glyph_condition_set,
                                                   {gid_f, gid_g}, {0, 1, 2});
    ASSERT_TRUE(sc.ok()) << sc;

    auto rejected = CandidateMerge::AssessPatchMerge(
        merger, ActivationCondition::and_segments({0, 2}, 0),
        ActivationCondition::and_segments({1, 2}, 0), std::nullopt);
    ASSERT_TRUE(rejected.ok()) << rejected.status();
    EXPECT_FALSE(rejected->has_value());
  }
}

TEST_F(
    CandidateMergeTest,
    ComputeCostDelta_BestCaseAsymmetricConditionCountsAndNoExclusivePreFilter) {
  // 1. One-sided ComputeCostDelta<true>: whichever segment in `merged_segments`
  // has more conditions is chosen as `rep`, so non-colliding conditions on
  // `rep` are never transformed or queried for patch size. Test both
  // rep == *min ({0, 1} when s0 has more conditions) and rep == *max ({0, 1}
  // when s1 has more conditions) using real Roboto segments.
  for (bool more_on_first : {true, false}) {
    Segment seg_many = {{'f'}};  // 'f': exclusive, fl ligature, fi ligature (3)
    Segment seg_few = {{'l'}};   // 'l': exclusive, fl ligature (2)
    std::vector<Segment> segments =
        more_on_first ? std::vector<Segment>{seg_many, seg_few, {{'i'}}}
                      : std::vector<Segment>{seg_few, seg_many, {{'i'}}};
    segment_index_t many_idx = more_on_first ? 0 : 1;
    segment_index_t few_idx = more_on_first ? 1 : 0;

    freq::UnicodeFrequencies frequencies{
        {{' ', ' '}, 100},
        {{'f', 'f'}, 80},
        {{'l', 'l'}, 70},
        {{'i', 'i'}, 40},
    };

    ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
        segmenter.brotli_quality(),
        segmenter.init_font_merging_brotli_quality(), resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = *context_or;
    ASSERT_FALSE(context->InertSegments().contains(many_idx));
    ASSERT_FALSE(context->InertSegments().contains(few_idx));

    const auto& groupings = context->glyph_groupings;
    ASSERT_EQ(groupings.TriggeringSegmentToConditions(many_idx).size(), 3u);
    ASSERT_EQ(groupings.TriggeringSegmentToConditions(few_idx).size(), 2u);

    GlyphSet g_many = groupings.ExclusiveGlyphs(many_idx);
    GlyphSet g_few = groupings.ExclusiveGlyphs(few_idx);
    GlyphSet g_fl = groupings.ConditionsAndGlyphs().at(
        ActivationCondition::and_segments({0, 1}, 0));
    ASSERT_FALSE(g_many.empty());
    ASSERT_FALSE(g_few.empty());
    ASSERT_FALSE(g_fl.empty());

    Merger merger = *Merger::New(
        context,
        MergeStrategy::CostBased(
            *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1),
        all, all);

    auto* size_cache = new MockPatchSizeCache();
    size_cache->SetPatchSize(g_many, 300);
    size_cache->SetPatchSize(g_few, 200);
    size_cache->SetPatchSize(g_fl, 140);
    context->patch_size_cache.reset(size_cache);

    double p_many = *merger.AggregateProbability(many_idx);
    double p_few = *merger.AggregateProbability(few_idx);
    double p_union = *merger.AggregateMergedProbability({0, 1});
    // Exclusive (many) + (few) + (many AND few) collapse into one exclusive
    // patch: largest=300, combined_inc - largest_inc = 200 + 140 = 340,
    // extra = 340 * 0.5 = 170 -> best size = 470.
    double expected_best = -p_many * (300 + 75) - p_few * (200 + 75) -
                           (p_many * p_few) * (140 + 75) + p_union * (470 + 75);

    size_cache->ResetCallCount();
    auto best =
        CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
    ASSERT_TRUE(best.ok()) << best.status();
    EXPECT_NEAR(*best, expected_best, 1e-9);
    // Only the 3 colliding patches (g_many, g_few, g_fl) are queried;
    // the non-colliding fi condition on many_idx is skipped.
    EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 3);
  }

  // 2. AllPairsMerger non-exclusive neighborhood pre-filter:
  // s0..s3 have zero exclusive glyphs (exclusive glyphs moved to init font).
  // s0 and s1 share composite conditions with s2 and collide into (s0 AND s2);
  // s3 has only a disjoint composite condition with s4 and must never have its
  // patch size queried during AllPairsMerger pair queuing.
  {
    std::vector<Segment> segments = {
        {{'a'}}, {{'b'}}, {{'c'}}, {{'d'}}, {{'e'}},
    };
    freq::UnicodeFrequencies frequencies{
        {{' ', ' '}, 100}, {{'a', 'a'}, 90}, {{'b', 'b'}, 85},
        {{'c', 'c'}, 80},  {{'d', 'd'}, 75}, {{'e', 'e'}, 70},
    };

    ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
        segmenter.brotli_quality(),
        segmenter.init_font_merging_brotli_quality(), resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = *context_or;

    glyph_id_t gid_a = *FontHelper::GetNominalGlyph(roboto.get(), 'a');
    glyph_id_t gid_b = *FontHelper::GetNominalGlyph(roboto.get(), 'b');
    glyph_id_t gid_c = *FontHelper::GetNominalGlyph(roboto.get(), 'c');
    glyph_id_t gid_d = *FontHelper::GetNominalGlyph(roboto.get(), 'd');
    glyph_id_t gid_e = *FontHelper::GetNominalGlyph(roboto.get(), 'e');
    ASSERT_TRUE(
        context->MoveGlyphsToInitFont({gid_a, gid_b, gid_c, gid_d, gid_e})
            .ok());

    glyph_id_t gid_g = *FontHelper::GetNominalGlyph(roboto.get(), 'g');
    glyph_id_t gid_h = *FontHelper::GetNominalGlyph(roboto.get(), 'h');
    glyph_id_t gid_i = *FontHelper::GetNominalGlyph(roboto.get(), 'i');
    // Colliding pair: gid_g is (s0 AND s2), gid_h is (s1 AND s2).
    context->glyph_condition_set.AddAndCondition(gid_g, 0);
    context->glyph_condition_set.AddAndCondition(gid_g, 2);
    context->glyph_condition_set.AddAndCondition(gid_h, 1);
    context->glyph_condition_set.AddAndCondition(gid_h, 2);
    // Disjoint pair: gid_i is (s3 AND s4).
    context->glyph_condition_set.AddAndCondition(gid_i, 3);
    context->glyph_condition_set.AddAndCondition(gid_i, 4);
    ASSERT_TRUE(context->glyph_groupings
                    .GroupGlyphs(context->SegmentationInfo(),
                                 context->glyph_condition_set,
                                 {gid_g, gid_h, gid_i}, {0, 1, 2, 3, 4})
                    .ok());

    class FailOnGlyphCache : public MockPatchSizeCache {
     public:
      explicit FailOnGlyphCache(glyph_id_t forbidden) : forbidden_(forbidden) {}
      absl::StatusOr<uint32_t> GetPatchSize(
          const ift::common::GlyphSet& gids) override {
        if (gids.contains(forbidden_)) {
          return absl::InternalError(
              "Disjoint non-exclusive segment patch unexpectedly queried.");
        }
        return MockPatchSizeCache::GetPatchSize(gids);
      }

     private:
      glyph_id_t forbidden_;
    };

    auto* size_cache = new FailOnGlyphCache(gid_i);
    size_cache->SetPatchSize({gid_g}, 200);
    size_cache->SetPatchSize({gid_h}, 200);
    size_cache->SetPatchSize({gid_g, gid_h}, 220);
    context->patch_size_cache.reset(size_cache);

    MergeStrategy strategy = MergeStrategy::CostBased(
        *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
    strategy.SetOptimizationCutoffFraction(0.0);

    Merger merger = *Merger::New(context, strategy, all, all);
    auto step1 = merger.TryNextMerge();
    ASSERT_TRUE(step1.ok()) << step1.status();
    ASSERT_TRUE(step1->has_value());
    EXPECT_EQ((*step1)->base_segment, 0u);
    EXPECT_EQ((*step1)->segments, (SegmentSet{0, 1}));
  }
}

TEST_F(CandidateMergeTest, ComputeCostDelta_BestCaseUntouchedClausePreFilter) {
  std::vector<Segment> segments = {
      {{'a'}}, {{'b'}}, {{'c'}}, {{'d'}}, {{'e'}}, {{'f'}}, {{'g'}}, {{'h'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 95}, {{'b', 'b'}, 90}, {{'c', 'c'}, 85},
      {{'d', 'd'}, 80},  {{'e', 'e'}, 75}, {{'f', 'f'}, 70}, {{'g', 'g'}, 65},
      {{'h', 'h'}, 60},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = *context_or;

  GlyphSet to_move;
  for (uint32_t cp : {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'}) {
    to_move.insert(*FontHelper::GetNominalGlyph(roboto.get(), cp));
  }
  ASSERT_TRUE(context->MoveGlyphsToInitFont(to_move).ok());

  // Set up synthetic multi-clause non-exclusive conditions on glyphs '0'..'7':
  // s0 has 5 conditions and s1 has 4 conditions, so ComputeCostDelta<true>
  // picks rep = 0, other = 1 for {0, 1}, and rep = 2 for {0, 1, 2}.
  // Colliding pair between s0 (rep) and s1 (other):
  //   g0 (gid_0): (s0 OR s2) AND (s3 OR s4) AND (s5 OR s6)
  //   g1 (gid_1): (s1 OR s2) AND (s3 OR s4) AND (s5 OR s6)
  // Internal collision among `other` (s1) conditions sharing untouched (s3 OR
  // s5):
  //   g2 (gid_2): (s1 OR s2) AND (s3 OR s5)
  //   g3 (gid_3): (s0 OR s1 OR s2) AND (s3 OR s5)
  // Non-colliding multi-clause conditions with unique untouched clauses:
  //   g4 (gid_4): (s1 OR s2) AND (s3 OR s4) AND (s7)
  //   g5 (gid_5): (s0 OR s2) AND (s3 OR s4) AND (s6 OR s7)
  //   g6 (gid_6): (s0 OR s2) AND (s5 OR s7)
  //   g7 (gid_7): (s0 OR s2) AND (s4 OR s7)
  glyph_id_t gid_0 = *FontHelper::GetNominalGlyph(roboto.get(), '0');
  glyph_id_t gid_1 = *FontHelper::GetNominalGlyph(roboto.get(), '1');
  glyph_id_t gid_2 = *FontHelper::GetNominalGlyph(roboto.get(), '2');
  glyph_id_t gid_3 = *FontHelper::GetNominalGlyph(roboto.get(), '3');
  glyph_id_t gid_4 = *FontHelper::GetNominalGlyph(roboto.get(), '4');
  glyph_id_t gid_5 = *FontHelper::GetNominalGlyph(roboto.get(), '5');
  glyph_id_t gid_6 = *FontHelper::GetNominalGlyph(roboto.get(), '6');
  glyph_id_t gid_7 = *FontHelper::GetNominalGlyph(roboto.get(), '7');

  auto set_cond = [&](glyph_id_t gid, std::vector<SegmentSet> groups) {
    context->glyph_condition_set.SetCondition(
        gid, ActivationCondition::composite_condition(groups, 0));
  };
  set_cond(gid_0, {{0, 2}, {3, 4}, {5, 6}});
  set_cond(gid_1, {{1, 2}, {3, 4}, {5, 6}});
  set_cond(gid_2, {{1, 2}, {3, 5}});
  set_cond(gid_3, {{0, 1, 2}, {3, 5}});
  set_cond(gid_4, {{1, 2}, {3, 4}, {7}});
  set_cond(gid_5, {{0, 2}, {3, 4}, {6, 7}});
  set_cond(gid_6, {{0, 2}, {5, 7}});
  set_cond(gid_7, {{0, 2}, {4, 7}});

  ASSERT_TRUE(context->glyph_groupings
                  .GroupGlyphs(
                      context->SegmentationInfo(), context->glyph_condition_set,
                      {gid_0, gid_1, gid_2, gid_3, gid_4, gid_5, gid_6, gid_7},
                      {0, 1, 2, 3, 4, 5, 6, 7})
                  .ok());

  ASSERT_EQ(context->glyph_groupings.TriggeringSegmentToConditions(0).size(),
            5u);
  ASSERT_EQ(context->glyph_groupings.TriggeringSegmentToConditions(1).size(),
            4u);

  class FailOnForbiddenGlyphCache : public MockPatchSizeCache {
   public:
    explicit FailOnForbiddenGlyphCache(GlyphSet forbidden)
        : forbidden_(std::move(forbidden)) {}
    void SetFailOnForbidden(bool fail) { fail_on_forbidden_ = fail; }
    absl::StatusOr<uint32_t> GetPatchSize(
        const ift::common::GlyphSet& gids) override {
      if (fail_on_forbidden_ && gids.intersects(forbidden_)) {
        return absl::InternalError(
            "Non-colliding condition patch unexpectedly queried.");
      }
      return MockPatchSizeCache::GetPatchSize(gids);
    }

   private:
    GlyphSet forbidden_;
    bool fail_on_forbidden_ = true;
  };

  auto* size_cache =
      new FailOnForbiddenGlyphCache(GlyphSet{gid_4, gid_5, gid_6, gid_7});
  size_cache->SetPatchSize({gid_0}, 200);
  size_cache->SetPatchSize({gid_1}, 200);
  size_cache->SetPatchSize({gid_2}, 250);
  size_cache->SetPatchSize({gid_3}, 250);
  size_cache->SetPatchSize({gid_0, gid_1}, 320);
  size_cache->SetPatchSize({gid_2, gid_3}, 390);
  size_cache->SetPatchSize({gid_4}, 200);
  size_cache->SetPatchSize({gid_5}, 200);
  size_cache->SetPatchSize({gid_6}, 200);
  size_cache->SetPatchSize({gid_7}, 200);
  context->patch_size_cache.reset(size_cache);

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)), 75, 1);
  strategy.SetOptimizationCutoffFraction(0.0);
  Merger merger = *Merger::New(context, strategy, all, all);

  // Pair merge {0, 1}: g4..g7 must be filtered before patch size lookup.
  size_cache->ResetCallCount();
  auto best_pair =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(best_pair.ok()) << best_pair.status();
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 4u);

  // 3-segment merge {0, 1, 2}: rep = 2; g0..g3 still collide while g4..g7
  // have unique untouched clauses and must never be queried.
  size_cache->ResetCallCount();
  auto best_triple =
      CandidateMerge::ComputeCostDelta<true>(merger, {0, 1, 2}, std::nullopt);
  ASSERT_TRUE(best_triple.ok()) << best_triple.status();
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 4u);
  EXPECT_LT(*best_triple, 0.0);

  size_cache->SetFailOnForbidden(false);
  auto exact_pair =
      CandidateMerge::ComputeCostDelta<false>(merger, {0, 1}, std::nullopt);
  ASSERT_TRUE(exact_pair.ok()) << exact_pair.status();
  EXPECT_LT(*best_pair, 0.0);
  EXPECT_LE(*best_pair, *exact_pair + 1e-9);
}

TEST_F(CandidateMergeTest, PatchMerge_ReturnsEmptyInvalidationSet) {
  std::vector<Segment> segments = {
      {{'a'}},
      {{'f', 'b'}},
      {{'i', 'd'}},
      {{'l', 'g'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 100}, {{'a', 'a'}, 95}, {{'f', 'f'}, 90},
      {{'i', 'i'}, 80},  {{'l', 'l'}, 80},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = *context_or;

  GlyphSet g0 = context->glyph_groupings.ExclusiveGlyphs(0);
  ASSERT_FALSE(g0.empty());
  const ActivationCondition cond_fi =
      ActivationCondition::and_segments({1, 2}, 0);
  const ActivationCondition cond_fl =
      ActivationCondition::and_segments({1, 3}, 0);
  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(cond_fi));
  ASSERT_TRUE(context->glyph_groupings.ConditionsAndGlyphs().contains(cond_fl));
  GlyphSet g_fi = context->glyph_groupings.ConditionsAndGlyphs().at(cond_fi);
  GlyphSet g_fl = context->glyph_groupings.ConditionsAndGlyphs().at(cond_fl);
  ASSERT_FALSE(g_fi.empty());
  ASSERT_FALSE(g_fl.empty());

  auto* size_cache = new HighDefaultPatchSizeCache(/*default_size=*/5000);
  size_cache->SetPatchSize({}, 10);
  for (const auto& [cond, glyphs] :
       context->glyph_groupings.ConditionsAndGlyphs()) {
    size_cache->SetPatchSize(glyphs, 30);
  }
  context->patch_size_cache.reset(size_cache);

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)),
      /*network_overhead_cost=*/75,
      /*min_group_size=*/1);
  strategy.SetUsePatchMerges(true);
  strategy.SetOptimizationCutoffFraction(0.0);

  // Cost-increasing patch merges must stop at PatchMergeBaselineCandidate
  // instead of returning/applying a baseline, and Apply() rejects baselines.
  Merger no_merge_merger = *Merger::New(context, strategy, all, all);
  auto baseline = CandidateMerge::PatchMergeBaselineCandidate(0.0);
  EXPECT_TRUE(baseline.IsBaseline());
  EXPECT_TRUE(absl::IsInternal(baseline.Apply(no_merge_merger).status()));
  auto none = no_merge_merger.TryNextMerge();
  ASSERT_TRUE(none.ok()) << none.status();
  EXPECT_FALSE(none->has_value());

  // Make merging (s1 AND s2) and (s1 AND s3) cost-reducing, and verify both
  // AssessPatchMerge()/Apply() and Merger::TryNextMerge() return an empty
  // InvalidationSet with no base_segment.
  GlyphSet g_fi_fl = g_fi;
  g_fi_fl.union_set(g_fl);
  size_cache->SetPatchSize(g_fi_fl, 30);

  Merger merger = *Merger::New(context, strategy, all, all);
  auto assessed =
      CandidateMerge::AssessPatchMerge(merger, cond_fi, cond_fl, baseline);
  ASSERT_TRUE(assessed.ok()) << assessed.status();
  ASSERT_TRUE(assessed->has_value());
  EXPECT_FALSE((*assessed)->IsBaseline());

  const SegmentSet inert_before = context->InertSegments();
  auto invalidation = merger.TryNextMerge();
  ASSERT_TRUE(invalidation.ok()) << invalidation.status();
  ASSERT_TRUE(invalidation->has_value());
  EXPECT_TRUE((*invalidation)->glyphs.empty());
  EXPECT_TRUE((*invalidation)->segments.empty());
  EXPECT_FALSE((*invalidation)->base_segment.has_value());

  ASSERT_TRUE(context->ReprocessChanged(**invalidation).ok());
  EXPECT_EQ(context->InertSegments(), inert_before);
  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::Or(cond_fi, cond_fl)),
            g_fi_fl);
  EXPECT_EQ(context->glyph_groupings.ConditionsAndGlyphs().at(
                ActivationCondition::exclusive_segment(0, 0)),
            g0);
}

TEST_F(CandidateMergeTest,
       PatchMerge_OutOfScopeClauseDoesNotBlockMinGroupSizeBaseline) {
  // Segments s0..s3 are in-scope (each already has 3 codepoints so segment
  // merging stops at MinimumGroupSize(3)); s4 and s5 are out-of-scope.
  std::vector<Segment> segments = {
      {{'A', 'B', 'C'}}, {{'D', 'E', 'G'}}, {{'H', 'J', 'K'}},
      {{'M', 'N', 'P'}}, {{'Q'}},           {{'R'}},
  };
  freq::UnicodeFrequencies frequencies{
      {{' ', ' '}, 1000}, {{'A', 'A'}, 400}, {{'D', 'D'}, 400},
      {{'H', 'H'}, 400},  {{'M', 'M'}, 10},  {{'Q', 'Q'}, 300},
      {{'R', 'R'}, 300},
  };

  SegmentSet inscope{0, 1, 2, 3};
  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = *context_or;

  glyph_id_t gid_f = *FontHelper::GetNominalGlyph(roboto.get(), 'f');
  glyph_id_t gid_g = *FontHelper::GetNominalGlyph(roboto.get(), 'g');
  // Base patch already meets min_group_size = 3 on its in-scope clause, while
  // sharing a smaller 2-segment out-of-scope clause (s4 OR s5).
  ActivationCondition cond_base =
      ActivationCondition::composite_condition({{0, 1, 2}, {4, 5}}, 0);
  // Candidate has in-scope size 1, so un-scoped EffectiveGroupSize() would see
  // merged (2) > candidate (1) and accept a positive-cost merge into cond_base.
  ActivationCondition cond_small =
      ActivationCondition::composite_condition({{3}, {4, 5}}, 0);
  context->glyph_condition_set.SetCondition(gid_f, cond_base);
  context->glyph_condition_set.SetCondition(gid_g, cond_small);
  ASSERT_TRUE(context->glyph_groupings
                  .GroupGlyphs(context->SegmentationInfo(),
                               context->glyph_condition_set, {gid_f, gid_g},
                               {0, 1, 2, 3, 4, 5})
                  .ok());

  auto* size_cache = new HighDefaultPatchSizeCache(/*default_size=*/50000);
  size_cache->SetPatchSize({}, 10);
  for (const auto& [cond, glyphs] :
       context->glyph_groupings.ConditionsAndGlyphs()) {
    size_cache->SetPatchSize(glyphs, cond == cond_base ? 1000 : 100);
  }
  size_cache->SetPatchSize({gid_f, gid_g}, 1150);
  context->patch_size_cache.reset(size_cache);

  MergeStrategy strategy = MergeStrategy::CostBased(
      *ProbabilityProfile::Unigram(std::move(frequencies)),
      /*network_overhead_cost=*/75,
      /*min_group_size=*/3);
  strategy.SetUsePatchMerges(true);
  strategy.SetOptimizationCutoffFraction(0.0);

  Merger merger = *Merger::New(context, strategy, inscope, inscope);
  auto next = merger.TryNextMerge();
  ASSERT_TRUE(next.ok()) << next.status();
  EXPECT_FALSE(next->has_value());
}

TEST_F(CandidateMergeTest,
       PatchMerge_OutOfScopeClauseDoesNotSuppressInScopeGroupGrowth) {
  std::vector<Segment> segments = {
      {{'A'}}, {{'B'}}, {{'C'}}, {{'D'}}, {{'E'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'A'}}, 0.40},          {{{'B'}}, 0.40},
      {{{'C'}}, 0.40},          {{{'D'}}, 0.40},
      {{{'E'}}, 0.50},          {{{'A', 'B'}}, 0.60},
      {{{'C', 'D'}}, 0.60},     {{{'A', 'B', 'C', 'D'}}, 0.90},
  };

  SegmentSet inscope{0, 1, 2, 3};
  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = *context_or;

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::make_shared<MockProbabilityCalculator>(probs)),
          /*network_overhead_cost=*/75,
          /*min_group_size=*/4),
      inscope, inscope);

  glyph_id_t gid_f = *FontHelper::GetNominalGlyph(roboto.get(), 'f');
  glyph_id_t gid_g = *FontHelper::GetNominalGlyph(roboto.get(), 'g');
  ActivationCondition cond_a =
      ActivationCondition::composite_condition({{0, 1}, {4}}, 0);
  ActivationCondition cond_b =
      ActivationCondition::composite_condition({{2, 3}, {4}}, 0);
  context->glyph_condition_set.SetCondition(gid_f, cond_a);
  context->glyph_condition_set.SetCondition(gid_g, cond_b);
  ASSERT_TRUE(context->glyph_groupings
                  .GroupGlyphs(context->SegmentationInfo(),
                               context->glyph_condition_set, {gid_f, gid_g},
                               {0, 1, 2, 3, 4})
                  .ok());

  auto* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({gid_f}, 500);
  size_cache->SetPatchSize({gid_g}, 500);
  size_cache->SetPatchSize({gid_f, gid_g}, 900);
  context->patch_size_cache.reset(size_cache);

  // Even though cost delta is positive (and out-of-scope clause {s4} stays
  // size 1), the in-scope group size grows from 2 to 4, so the merge must be
  // allowed when no baseline is provided.
  auto result =
      CandidateMerge::AssessPatchMerge(merger, cond_a, cond_b, std::nullopt);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_TRUE(result->has_value());
  EXPECT_GT((*result)->CostDelta(), 0.0);
}

TEST_F(CandidateMergeTest,
       AssessPatchMerge_BestCasePrunesNonIncreasingPositiveDelta) {
  std::vector<Segment> segments = {
      {{'A'}},
      {{'B'}},
      {{'C'}},
      {{'D'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'A'}}, 0.90},       {{{'B'}}, 0.90},       {{{'A', 'B'}}, 0.90},
      {{{'C'}}, 0.05},       {{{'D'}}, 0.05},       {{{'C', 'D'}}, 0.05},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = *context_or;

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(std::make_shared<MockProbabilityCalculator>(probs)),
          /*network_overhead_cost=*/75,
          /*min_group_size=*/1),
      all, all);

  glyph_id_t gid_f = *FontHelper::GetNominalGlyph(roboto.get(), 'f');
  glyph_id_t gid_g = *FontHelper::GetNominalGlyph(roboto.get(), 'g');
  ActivationCondition cond_a = ActivationCondition::or_segments({0, 1}, 0);
  ActivationCondition cond_b =
      ActivationCondition::composite_condition({{0, 1}, {2, 3}}, 0);
  context->glyph_condition_set.SetCondition(gid_f, cond_a);
  context->glyph_condition_set.SetCondition(gid_g, cond_b);
  ASSERT_TRUE(context->glyph_groupings
                  .GroupGlyphs(context->SegmentationInfo(),
                               context->glyph_condition_set, {gid_f, gid_g},
                               {0, 1, 2, 3})
                  .ok());

  auto* size_cache = new MockPatchSizeCache();
  size_cache->SetPatchSize({gid_f}, 1000);
  size_cache->SetPatchSize({gid_g}, 1000);
  size_cache->SetPatchSize({gid_f, gid_g}, 1600);
  context->patch_size_cache.reset(size_cache);

  // Merged condition simplifies to cond_a, so effective group size does not
  // increase (2 -> 2) and best_case_delta (+401.625) >= 0.0 must reject early
  // without sizing the merged glyph set {gid_f, gid_g}.
  size_cache->ResetCallCount();
  auto rejected_no_baseline =
      CandidateMerge::AssessPatchMerge(merger, cond_a, cond_b, std::nullopt);
  ASSERT_TRUE(rejected_no_baseline.ok()) << rejected_no_baseline.status();
  EXPECT_FALSE(rejected_no_baseline->has_value());
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 2u);

  // A positive best_merge_candidate threshold must also clamp down to 0.0 when
  // group size does not increase.
  size_cache->ResetCallCount();
  auto rejected_pos_baseline = CandidateMerge::AssessPatchMerge(
      merger, cond_a, cond_b, CandidateMerge::PatchMergeBaselineCandidate(1000.0));
  ASSERT_TRUE(rejected_pos_baseline.ok()) << rejected_pos_baseline.status();
  EXPECT_FALSE(rejected_pos_baseline->has_value());
  EXPECT_EQ(size_cache->GetPatchSizeCallCount(), 2u);
}

class RecordingPatchSizeCache : public MockPatchSizeCache {
 public:
  absl::StatusOr<uint32_t> GetPatchSize(
      const ift::common::GlyphSet& gids) override {
    queried_.push_back(gids);
    return MockPatchSizeCache::GetPatchSize(gids);
  }

  bool WasQueried(const ift::common::GlyphSet& gids) const {
    return std::find(queried_.begin(), queried_.end(), gids) != queried_.end();
  }

 private:
  std::vector<ift::common::GlyphSet> queried_;
};

TEST_F(CandidateMergeTest,
       ComputeInitFontCostDelta_PrecomputedOverloadMatches) {
  std::vector<Segment> segments = {
      {{'b'}},
  };
  std::vector<std::pair<Segment, double>> segment_probabilities = {
      {{{'b'}}, 0.95},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context_or = SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);
  ASSERT_TRUE(context_or.ok()) << context_or.status();
  std::shared_ptr<SegmentationContext> context = std::move(*context_or);

  Merger merger = *Merger::New(
      context,
      MergeStrategy::CostBased(
          ProbabilityProfile(
              std::make_shared<MockProbabilityCalculator>(segment_probabilities)),
          75, 4),
      all, all);

  glyph_id_t g_b = *FontHelper::GetNominalGlyph(roboto.get(), 'b');
  GlyphSet init_glyphs = context->SegmentationInfo().InitFontGlyphs();
  GlyphSet init_plus_b = init_glyphs;
  init_plus_b.insert(g_b);

  auto* mock_cache = new MockPatchSizeCache();
  uint32_t init_size = 1000;
  mock_cache->SetPatchSize(init_glyphs, init_size);
  mock_cache->SetPatchSize({g_b}, 100);
  context->patch_size_cache_for_init_font.reset(mock_cache);

  ActivationCondition cond_b = ActivationCondition::exclusive_segment(0, 0);
  EXPECT_NEAR(
      CandidateMerge::ComputeBestCaseInitFontCostDelta(merger, 0.95, 100),
      *CandidateMerge::ComputeBestCaseInitFontCostDelta(merger, cond_b, {g_b}),
      1e-9);

  flat_hash_map<GlyphSet, uint32_t> map_smallest;
  uint32_t scalar_smallest = UINT32_MAX;

  for (uint32_t after_size : {1100u, 1200u, 1050u, 950u}) {
    mock_cache->SetPatchSize(init_plus_b, after_size);
    auto expected = CandidateMerge::ComputeInitFontCostDelta(
        merger, init_size, cond_b, {g_b}, map_smallest);
    auto actual = CandidateMerge::ComputeInitFontCostDelta(
        merger, init_size, cond_b, {g_b}, 0.95, 100, scalar_smallest);
    ASSERT_TRUE(expected.ok()) << expected.status();
    ASSERT_TRUE(actual.ok()) << actual.status();
    EXPECT_DOUBLE_EQ(*actual, *expected);
    EXPECT_EQ(scalar_smallest, map_smallest.at({g_b}));
  }
}

TEST_F(CandidateMergeTest,
       MoveSegmentsToInitFont_NonInertMovesAreBatched) {
  glyph_id_t g_f = *FontHelper::GetNominalGlyph(roboto.get(), 'f');
  glyph_id_t g_i = *FontHelper::GetNominalGlyph(roboto.get(), 'i');
  constexpr glyph_id_t g_fi = 444;
  constexpr glyph_id_t g_ffi = 446;

  std::vector<Segment> segments = {
      {{'f'}},
      {{'i'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'f'}}, 0.95},
      {{{'i'}}, 0.90},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context = *SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);

  ProbabilityProfile profile(
      std::make_shared<MockProbabilityCalculator>(probs),
      /*init_font_merge_threshold=*/-100.0);
  Merger merger = *Merger::New(
      context, MergeStrategy::CostBased(std::move(profile), 75, 1),
      SegmentSet{0, 1}, SegmentSet{0, 1});

  GlyphSet init_glyphs = context->SegmentationInfo().InitFontGlyphs();
  GlyphSet after_f = init_glyphs;
  after_f.insert(g_f);
  GlyphSet after_i = init_glyphs;
  after_i.insert(g_i);
  GlyphSet after_f_i = after_f;
  after_f_i.insert(g_i);

  auto* cache = new RecordingPatchSizeCache();
  cache->SetPatchSize(init_glyphs, 1000);
  cache->SetPatchSize({g_f}, 100);
  cache->SetPatchSize({g_i}, 100);
  // Keep conjunctive ligature patch above threshold (-67.675 >= -100).
  cache->SetPatchSize({g_fi, g_ffi}, 10);
  // delta(f | init) = 40 - 0.95 * 175 = -126.25
  cache->SetPatchSize(after_f, 1040);
  // delta(i | init) = 45 - 0.90 * 175 = -112.50 (< -100)
  cache->SetPatchSize(after_i, 1045);
  // delta(i | init+f) = (1200 - 1040) - 0.90 * 175 = +2.50 (>= -100)
  cache->SetPatchSize(after_f_i, 1200);
  context->patch_size_cache_for_init_font.reset(cache);

  ASSERT_TRUE(merger.MoveSegmentsToInitFont(0).ok());
  EXPECT_TRUE(context->InertSegments().empty());
  EXPECT_TRUE(context->SegmentationInfo().InitFontGlyphs().contains(g_f));
  EXPECT_TRUE(context->SegmentationInfo().InitFontGlyphs().contains(g_i));
  EXPECT_TRUE(cache->WasQueried(after_i));
}

TEST_F(CandidateMergeTest,
       MoveSegmentsToInitFont_InertMovesAreBatched) {
  std::vector<Segment> segments = {
      {{'b'}},
      {{'c'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'b'}}, 0.95},
      {{{'c'}}, 0.90},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context = *SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);

  ProbabilityProfile profile(
      std::make_shared<MockProbabilityCalculator>(probs),
      /*init_font_merge_threshold=*/-100.0);
  Merger merger = *Merger::New(
      context, MergeStrategy::CostBased(std::move(profile), 75, 1),
      SegmentSet{0, 1}, SegmentSet{0, 1});

  ASSERT_TRUE(context->InertSegments().contains(0));
  ASSERT_TRUE(context->InertSegments().contains(1));

  glyph_id_t g_b = *FontHelper::GetNominalGlyph(roboto.get(), 'b');
  glyph_id_t g_c = *FontHelper::GetNominalGlyph(roboto.get(), 'c');
  GlyphSet init_glyphs = context->SegmentationInfo().InitFontGlyphs();
  GlyphSet after_b = init_glyphs;
  after_b.insert(g_b);
  GlyphSet after_c = init_glyphs;
  after_c.insert(g_c);
  GlyphSet after_b_c = after_b;
  after_b_c.insert(g_c);

  auto* cache = new MockPatchSizeCache();
  cache->SetPatchSize(init_glyphs, 1000);
  cache->SetPatchSize({g_b}, 100);
  cache->SetPatchSize({g_c}, 100);
  cache->SetPatchSize(after_b, 1040);
  cache->SetPatchSize(after_c, 1045);
  // Would fail if checked sequentially after moving g_b, so both moving proves
  // Phase 1 inert batching evaluates candidates against the same init font.
  cache->SetPatchSize(after_b_c, 1200);
  context->patch_size_cache_for_init_font.reset(cache);

  ASSERT_TRUE(merger.MoveSegmentsToInitFont(0).ok());
  EXPECT_TRUE(context->SegmentationInfo().InitFontGlyphs().contains(g_b));
  EXPECT_TRUE(context->SegmentationInfo().InitFontGlyphs().contains(g_c));
}

TEST_F(CandidateMergeTest,
       MoveSegmentsToInitFont_SkipsPatchSizeWhenProbabilityCannotBeatThreshold) {
  std::vector<Segment> segments = {
      {{'b'}},
      {{'c'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'b'}}, 0.95},
      // P = 0.10 <= best_case_reduction (0.5) and -0.10 * 75 = -7.5 >= -30.
      {{{'c'}}, 0.10},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context = *SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {'a'}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);

  ProbabilityProfile profile(
      std::make_shared<MockProbabilityCalculator>(probs),
      /*init_font_merge_threshold=*/-30.0);
  Merger merger = *Merger::New(
      context, MergeStrategy::CostBased(std::move(profile), 75, 1),
      SegmentSet{0, 1}, SegmentSet{0, 1});

  glyph_id_t g_b = *FontHelper::GetNominalGlyph(roboto.get(), 'b');
  glyph_id_t g_c = *FontHelper::GetNominalGlyph(roboto.get(), 'c');
  GlyphSet init_glyphs = context->SegmentationInfo().InitFontGlyphs();
  GlyphSet after_b = init_glyphs;
  after_b.insert(g_b);

  auto* cache = new RecordingPatchSizeCache();
  cache->SetPatchSize(init_glyphs, 1000);
  cache->SetPatchSize({g_b}, 100);
  cache->SetPatchSize(after_b, 1010);
  context->patch_size_cache_for_init_font.reset(cache);

  ASSERT_TRUE(merger.MoveSegmentsToInitFont(0).ok());
  EXPECT_TRUE(context->SegmentationInfo().InitFontGlyphs().contains(g_b));
  EXPECT_FALSE(context->SegmentationInfo().InitFontGlyphs().contains(g_c));
  EXPECT_FALSE(cache->WasQueried({g_c}));
}

TEST_F(CandidateMergeTest,
       AggregateProbabilityCacheInvalidatesOnSegmentChange) {
  std::vector<Segment> segments = {
      {{'a'}},
      {{'b'}},
      {{'c'}},
      {{'d'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'a'}}, 0.8},       {{{'b'}}, 0.6},       {{{'c'}}, 0.4},
      {{{'d'}}, 0.5},       {{{'a', 'b'}}, 0.9},  {{{'a', 'c'}}, 0.85},
      {{{'d', 'b'}}, 0.72}, {{{'d', 'c'}}, 0.65},
  };

  ClosureGlyphSegmenter segmenter(8, 8, DEP_GRAPH_ONLY, resolver);
  auto context = *SegmentationContext::InitializeSegmentationContext(
      roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
      segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
      resolver);

  Merger merger =
      *Merger::New(context,
                   MergeStrategy::CostBased(
                       ProbabilityProfile(
                           std::make_shared<MockProbabilityCalculator>(probs)),
                       75, 1),
                   all, all);

  ActivationCondition cond =
      ActivationCondition::composite_condition({{0, 1}, {0, 2}}, 0);
  // First call populates cache; second call hits cache.
  EXPECT_DOUBLE_EQ(*merger.AggregateProbability(cond), 0.9 * 0.85);
  EXPECT_DOUBLE_EQ(*merger.AggregateProbability(cond), 0.9 * 0.85);

  // Mutating segments bumps SegmentList epoch and invalidates condition cache.
  ASSERT_TRUE(context
                  ->ResetSegments({Segment{{'d'}}, Segment{{'b'}},
                                   Segment{{'c'}}, Segment{{'a'}}})
                  .ok());
  // Now {0, 1} == {'d', 'b'} (0.72) and {0, 2} == {'d', 'c'} (0.65).
  EXPECT_DOUBLE_EQ(*merger.AggregateProbability(cond), 0.72 * 0.65);
}

TEST_F(CandidateMergeTest,
       ComputePatchMergeDetails_MultiClauseAndSingleClauseParity) {
  std::vector<Segment> segments = {
      {{'A'}}, {{'B'}}, {{'C'}}, {{'D'}}, {{'E'}}, {{'F'}},
  };
  std::vector<std::pair<Segment, double>> probs = {
      {{{'A'}}, 0.5}, {{{'B'}}, 0.5}, {{{'C'}}, 0.5},
      {{{'D'}}, 0.5}, {{{'E'}}, 0.5}, {{{'F'}}, 0.5},
  };

  auto run_check = [&](ift::config::ConditionAnalysisMode mode) {
    ClosureGlyphSegmenter segmenter(8, 8, mode, resolver);
    auto context_or = SegmentationContext::InitializeSegmentationContext(
        roboto.get(), {}, segments, segmenter.condition_analysis_mode(),
        segmenter.brotli_quality(), segmenter.init_font_merging_brotli_quality(),
        resolver);
    ASSERT_TRUE(context_or.ok()) << context_or.status();
    std::shared_ptr<SegmentationContext> context = std::move(*context_or);

    Merger merger =
        *Merger::New(context,
                     MergeStrategy::CostBased(
                         ProbabilityProfile(
                             std::make_shared<MockProbabilityCalculator>(probs)),
                         75, 1),
                     all, all);

    glyph_id_t gid_A = *FontHelper::GetNominalGlyph(roboto.get(), 'A');
    glyph_id_t gid_B = *FontHelper::GetNominalGlyph(roboto.get(), 'B');
    glyph_id_t gid_C = *FontHelper::GetNominalGlyph(roboto.get(), 'C');
    glyph_id_t gid_D = *FontHelper::GetNominalGlyph(roboto.get(), 'D');
    glyph_id_t gid_E = *FontHelper::GetNominalGlyph(roboto.get(), 'E');

    // Set up pre-combination conditions:
    // gid_A: s0 AND s1 (2 clauses)
    // gid_B: s2 (1 clause)
    // gid_C: s3 AND s4 (2 clauses)
    // gid_D: s5 (1 clause)
    // gid_E: s0 OR s3 (1 clause, disjunctive)
    context->glyph_condition_set.InvalidateGlyphInformation(
        GlyphSet{gid_A, gid_B, gid_C, gid_D, gid_E});
    context->glyph_condition_set.AddAndCondition(gid_A, 0);
    context->glyph_condition_set.AddAndCondition(gid_A, 1);
    context->glyph_condition_set.AddAndCondition(gid_B, 2);
    context->glyph_condition_set.AddAndCondition(gid_C, 3);
    context->glyph_condition_set.AddAndCondition(gid_C, 4);
    context->glyph_condition_set.AddAndCondition(gid_D, 5);
    context->glyph_condition_set.AddOrCondition(gid_E, 0);
    context->glyph_condition_set.AddOrCondition(gid_E, 3);

    ASSERT_TRUE(context->glyph_groupings
                    .GroupGlyphs(context->SegmentationInfo(),
                                 context->glyph_condition_set,
                                 {gid_A, gid_B, gid_C, gid_D, gid_E},
                                 {0, 1, 2, 3, 4, 5})
                    .ok());

    // Pre-combine {gid_A, gid_B} -> (s0 OR s2) AND (s1 OR s2) (2 clauses in
    // DEP_GRAPH_ONLY, simplified in DEP_GRAPH_ONLY_WITH_SIMPLIFICATION),
    // and {gid_C, gid_D} -> (s3 OR s5) AND (s4 OR s5).
    ASSERT_TRUE(
        context->glyph_groupings.CombinePatches({gid_A}, {gid_B}).ok());
    ASSERT_TRUE(
        context->glyph_groupings.CombinePatches({gid_C}, {gid_D}).ok());
    ASSERT_TRUE(context->glyph_groupings
                    .GroupGlyphs(context->SegmentationInfo(),
                                 context->glyph_condition_set, {}, {})
                    .ok());

    const ActivationCondition* cond_ab =
        context->glyph_groupings.GlyphToCondition(gid_A);
    const ActivationCondition* cond_cd =
        context->glyph_groupings.GlyphToCondition(gid_C);
    const ActivationCondition* cond_e =
        context->glyph_groupings.GlyphToCondition(gid_E);
    ASSERT_NE(cond_ab, nullptr);
    ASSERT_NE(cond_cd, nullptr);
    ASSERT_NE(cond_e, nullptr);

    // Build expected conditions from pre-combination conditions via OrAll.
    std::vector<const ActivationCondition*> pre_ab_cd = {
        context->glyph_groupings.GlyphToConditionPrecombination(gid_A),
        context->glyph_groupings.GlyphToConditionPrecombination(gid_B),
        context->glyph_groupings.GlyphToConditionPrecombination(gid_C),
        context->glyph_groupings.GlyphToConditionPrecombination(gid_D),
    };
    ActivationCondition expected_ab_cd =
        *ActivationCondition::OrAll(pre_ab_cd);
    if (mode == DEP_GRAPH_ONLY_WITH_SIMPLIFICATION) {
      expected_ab_cd = expected_ab_cd.NonCompositeSuperset();
    }

    // 1. Multi-clause + multi-clause merge (falls back to OrAll of
    // pre-combination conditions).
    auto details_ab_cd =
        CandidateMerge::ComputePatchMergeDetails(merger, *cond_ab, *cond_cd);
    ASSERT_TRUE(details_ab_cd.ok()) << details_ab_cd.status();
    EXPECT_EQ(details_ab_cd->merged_condition, expected_ab_cd);
    if (mode == DEP_GRAPH_ONLY) {
      EXPECT_GT(cond_ab->conditions().size(), 1u);
      EXPECT_GT(cond_cd->conditions().size(), 1u);
      EXPECT_EQ(details_ab_cd->merged_condition,
                ActivationCondition::Or(*cond_ab, *cond_cd));
    }

    // 2. Single-clause + multi-clause fast path (both argument orders).
    std::vector<const ActivationCondition*> pre_ab_e = {
        context->glyph_groupings.GlyphToConditionPrecombination(gid_A),
        context->glyph_groupings.GlyphToConditionPrecombination(gid_B),
        context->glyph_groupings.GlyphToConditionPrecombination(gid_E),
    };
    ActivationCondition expected_ab_e = *ActivationCondition::OrAll(pre_ab_e);
    if (mode == DEP_GRAPH_ONLY_WITH_SIMPLIFICATION) {
      expected_ab_e = expected_ab_e.NonCompositeSuperset();
    }

    auto details_ab_e =
        CandidateMerge::ComputePatchMergeDetails(merger, *cond_ab, *cond_e);
    ASSERT_TRUE(details_ab_e.ok()) << details_ab_e.status();
    EXPECT_EQ(details_ab_e->merged_condition, expected_ab_e);

    auto details_e_ab =
        CandidateMerge::ComputePatchMergeDetails(merger, *cond_e, *cond_ab);
    ASSERT_TRUE(details_e_ab.ok()) << details_e_ab.status();
    EXPECT_EQ(details_e_ab->merged_condition, expected_ab_e);
  };

  run_check(DEP_GRAPH_ONLY);
  run_check(DEP_GRAPH_ONLY_WITH_SIMPLIFICATION);
}

}  // namespace ift::encoder
