#include "ift/freq/bigram_probability_calculator.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/types/span.h"
#include "gtest/gtest.h"
#include "ift/common/int_set.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/probability_calculator.h"
#include "ift/freq/unicode_frequencies.h"

using ift::common::SegmentSet;
using ift::encoder::Segment;
using ift::encoder::SegmentList;
using ift::encoder::SubsetDefinition;

namespace ift::freq {

TEST(BigramProbabilityCalculatorTest, ComputeProbability) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 50},

      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},  {{'a', 'd'}, 45},
      {{'b', 'd'}, 17},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments = SegmentList::Create({
      Segment{{'a'}},
      Segment{{'b'}},
      Segment{{'c'}},
      Segment{{'a', 'b'}},
      Segment{{'a', 'b', 'd'}},
      Segment{{}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  ASSERT_EQ(seg_calc->ComputeProbability(5), (ProbabilityBound{1, 1}));

  ASSERT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.7, 0.7}));
  ASSERT_EQ(seg_calc->ComputeProbability(1), (ProbabilityBound{0.6, 0.6}));
  ASSERT_EQ(seg_calc->ComputeProbability(2), (ProbabilityBound{1.0, 1.0}));

  double Pab = 0.70 + 0.60 - 0.40;  // 0.9
  ASSERT_EQ(seg_calc->ComputeProbability(3), (ProbabilityBound{Pab, Pab}));

  double Pbd = 0.60 + 0.50 - 0.17;
  double Pabd_upper =
      0.70 + 0.60 + 0.50 - 0.40 - 0.45;  // sum(Pi) - P(a and b) - P(a and d)
  auto b = seg_calc->ComputeProbability(4);
  ASSERT_DOUBLE_EQ(b.Min(), Pbd);
  ASSERT_DOUBLE_EQ(b.Max(), Pabd_upper);

  // Standalone SubsetDefinition overload matches bound segment computations.
  EXPECT_EQ(calc->ComputeProbability(SubsetDefinition{}),
            (ProbabilityBound{1, 1}));
  EXPECT_EQ(calc->ComputeProbability(SubsetDefinition{'a'}),
            (ProbabilityBound{0.7, 0.7}));
  EXPECT_EQ(calc->ComputeProbability(SubsetDefinition{'c'}),
            (ProbabilityBound{1.0, 1.0}));
  EXPECT_EQ(calc->ComputeProbability(SubsetDefinition{'a', 'b'}),
            (ProbabilityBound{Pab, Pab}));
  auto b_standalone = calc->ComputeProbability(SubsetDefinition{'a', 'b', 'd'});
  EXPECT_DOUBLE_EQ(b_standalone.Min(), Pbd);
  EXPECT_DOUBLE_EQ(b_standalone.Max(), Pabd_upper);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_Cached) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  auto segments = SegmentList::Create({
      Segment{{'a', 'b'}},
  });

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // Call once to populate cache
  seg_calc->ComputeProbability(0);

  // Call again to use cache
  double Pab = 0.70 + 0.60 - 0.40;
  ASSERT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{Pab, Pab}));
}

TEST(BigramProbabilityCalculatorTest, ComputeMergedProbability) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},

      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments = SegmentList::Create({
      Segment{{'a'}},
      Segment{{'b'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  double Pab = 0.70 + 0.60 - 0.40;
  ASSERT_EQ(seg_calc->ComputeMergedProbability({0, 1}),
            (ProbabilityBound{Pab, Pab}));
}

TEST(BigramProbabilityCalculatorTest, ComputeMergedProbability_Complex) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 55},
      {{'e', 'e'}, 65}, {{'a', 'b'}, 40}, {{'a', 'c'}, 50},  {{'b', 'c'}, 60},
      {{'a', 'd'}, 30}, {{'b', 'd'}, 20}, {{'c', 'd'}, 35},  {{'a', 'e'}, 5},
      {{'b', 'e'}, 10}, {{'c', 'e'}, 15}, {{'d', 'e'}, 20},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments = SegmentList::Create({
      Segment{{'a', 'b'}},
      Segment{{'c', 'd'}},
      Segment{{'a', 'b', 'c', 'd'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  ProbabilityBound expected = seg_calc->ComputeProbability(2);
  ASSERT_EQ(seg_calc->ComputeMergedProbability({0, 1}), expected);

  expected = seg_calc->ComputeProbability(0);
  ASSERT_EQ(seg_calc->ComputeMergedProbability({0}), expected);

  segments->Reset({
      {{'a', 'd'}},
      {{'b', 'e'}},
      {{'c'}},
      {{'a', 'b', 'c', 'd', 'e'}},
  });

  expected = seg_calc->ComputeProbability(3);
  ProbabilityBound actual = seg_calc->ComputeMergedProbability({0, 1, 2});
  ASSERT_NEAR(actual.Min(), expected.Min(), 1e-9);
  ASSERT_NEAR(actual.Max(), expected.Max(), 1e-9);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_Clamped) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 10}, {{'b', 'b'}, 20}, {{'c', 'c'}, 100},

      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  auto segments = SegmentList::Create({
      Segment{{'a', 'b'}},
  });

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  auto b = seg_calc->ComputeProbability(0);
  ASSERT_DOUBLE_EQ(b.Min(), 0.2);  // P(b) sets a lower bound in this case
  ASSERT_DOUBLE_EQ(b.Max(), 0.2);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_ClampedUpper) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 80}, {{'b', 'b'}, 90}, {{'c', 'c'}, 100},

      {{'a', 'b'}, 10}, {{'a', 'c'}, 10}, {{'b', 'c'}, 10},
  };

  auto segments = SegmentList::Create({
      Segment{{'a', 'b'}},
  });

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  auto b = seg_calc->ComputeProbability(0);
  ASSERT_DOUBLE_EQ(b.Min(), 1.0);  // P(b) sets a lower bound in this case
  ASSERT_DOUBLE_EQ(b.Max(), 1.0);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_WithLayoutTags) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70},
      {{'c', 'c'}, 100},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  SubsetDefinition def;
  def.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));

  auto segments = SegmentList::Create({Segment{def}});
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // P(liga) = 0.001
  // Codepoints are empty, so codepoints_bound = {0, 0}
  // Combined: Lower = max(0, 0.001) = 0.001
  //           Upper = min(1.0, 0 + 0.001) = 0.001
  ASSERT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.001, 0.001}));
  ASSERT_EQ(calc->ComputeProbability(def), (ProbabilityBound{0.001, 0.001}));

  // Add another tag
  def.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));
  segments->Set(0, Segment{def});

  // P(ccmp) = 0.001
  // Combined tags probability:
  // features_min = 0.001
  // features_sum = 0.002
  // Lower = max(0, 0.001) = 0.001
  // Upper = min(1.0, 0 + 0.002) = 0.002
  ASSERT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.001, 0.002}));
  ASSERT_EQ(calc->ComputeProbability(def), (ProbabilityBound{0.001, 0.002}));

  // Add a codepoint
  def.codepoints.insert('a');
  segments->Set(0, Segment{def});
  // P(a) = 0.7
  // codepoints_bound = {0.7, 0.7}
  // Lower = max(0.7, 0.001) = 0.7
  // Upper = min(1.0, 0.7 + 0.002) = 0.702
  ASSERT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.7, 0.702}));
  ASSERT_EQ(calc->ComputeProbability(def), (ProbabilityBound{0.7, 0.702}));
}

TEST(BigramProbabilityCalculatorTest, ComputeConjunctiveProbability) {
  UnicodeFrequencies freqs;
  BigramProbabilityCalculator calculator(std::move(freqs));

  ProbabilityBound b1(0.8, 0.9);
  ProbabilityBound b2(0.7, 0.8);

  std::vector<ProbabilityBound> bounds = {b1, b2};

  // sum(min) = 0.8 + 0.7 = 1.5
  // n = 2
  // min = 1.5 - 2 + 1 = 0.5
  // max = min(0.9, 0.8) = 0.8
  ProbabilityBound result = calculator.ComputeConjunctiveProbability(bounds);
  ASSERT_DOUBLE_EQ(result.Min(), 0.5);
  ASSERT_DOUBLE_EQ(result.Max(), 0.8);
}

TEST(BigramProbabilityCalculatorTest, ComputeConjunctiveProbability_Clamped) {
  UnicodeFrequencies freqs;
  BigramProbabilityCalculator calculator(std::move(freqs));

  ProbabilityBound b1(0.1, 0.2);
  ProbabilityBound b2(0.3, 0.4);
  ProbabilityBound b3(0.5, 0.6);

  std::vector<ProbabilityBound> bounds = {b1, b2, b3};

  // sum(min) = 0.1 + 0.3 + 0.5 = 0.9
  // n = 3
  // min = max(0.0, 0.9 - 3 + 1) = 0.0
  // max = min(0.2, 0.4, 0.6) = 0.2
  ProbabilityBound result = calculator.ComputeConjunctiveProbability(bounds);
  ASSERT_DOUBLE_EQ(result.Min(), 0.0);
  ASSERT_DOUBLE_EQ(result.Max(), 0.2);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeConjunctiveProbabilitySingleSegment) {
  UnicodeFrequencies freqs;
  BigramProbabilityCalculator calculator(std::move(freqs));

  ProbabilityBound b1(0.1, 0.2);

  std::vector<ProbabilityBound> bounds = {b1};

  // sum(min) = 0.1
  // n = 1
  // min = 0.1 - 1 + 1 = 0.1
  // max = 0.2
  ProbabilityBound result = calculator.ComputeConjunctiveProbability(bounds);
  ASSERT_DOUBLE_EQ(result.Min(), 0.1);
  ASSERT_DOUBLE_EQ(result.Max(), 0.2);
}

TEST(BigramProbabilityCalculatorTest, ComputeConjunctiveProbabilityNoSegments) {
  UnicodeFrequencies freqs;
  BigramProbabilityCalculator calculator(std::move(freqs));

  std::vector<ProbabilityBound> bounds;

  // sum(min) = 0
  // n = 0
  // min = 0 - 0 + 1 = 1.0
  // max = 1.0
  ProbabilityBound result = calculator.ComputeConjunctiveProbability(bounds);
  ASSERT_DOUBLE_EQ(result.Min(), 1.0);
  ASSERT_DOUBLE_EQ(result.Max(), 1.0);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_LruEviction) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies), 2);
  auto segments = SegmentList::Create({
      Segment{{'a'}},
      Segment{{'b'}},
      Segment{{'c'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  seg_calc->ComputeProbability(0);
  seg_calc->ComputeProbability(1);
  // Third entry will cause eviction
  seg_calc->ComputeProbability(2);
  // Recompute evicted entry
  ASSERT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.7, 0.7}));
}

TEST(BigramProbabilityCalculatorTest, SegmentCacheAutoInvalidates) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments =
      SegmentList::Create({Segment{{'a'}}, Segment{{'b'}}, Segment{{'c'}}});
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);
  // Populate segment 0 with {'a'} (prob 0.7)
  EXPECT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.7, 0.7}));

  // Mutate segment 0: cache automatically invalidates via epoch bump.
  segments->Set(0, Segment{{'b'}});
  EXPECT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.6, 0.6}));

  // Reset segments: cache automatically invalidates and resizes.
  segments->Reset({Segment{{'a'}}, Segment{{'b'}}});
  double Pab = 0.70 + 0.60 - 0.40;
  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{0, 1}),
            (ProbabilityBound{Pab, Pab}));
  EXPECT_THROW(seg_calc->ComputeProbability(2), std::out_of_range);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_SegmentIndices_Complex) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 55},
      {{'e', 'e'}, 65}, {{'a', 'b'}, 40}, {{'a', 'c'}, 50},  {{'b', 'c'}, 60},
      {{'a', 'd'}, 30}, {{'b', 'd'}, 20}, {{'c', 'd'}, 35},  {{'a', 'e'}, 5},
      {{'b', 'e'}, 10}, {{'c', 'e'}, 15}, {{'d', 'e'}, 20},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments = SegmentList::Create({
      Segment{{'a', 'b'}},
      Segment{{'c', 'd'}},
      Segment{{'e'}},
      Segment{{'a', 'b', 'c', 'd'}},
      Segment{{'a', 'b', 'e'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // Empty segment set returns [1.0, 1.0].
  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{}),
            (ProbabilityBound{1.0, 1.0}));

  // Single segment delegates to ComputeProbability.
  ProbabilityBound expected_single = seg_calc->ComputeProbability(0);
  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{0}), expected_single);

  // Two multi-codepoint segments.
  ProbabilityBound expected_ab_cd = seg_calc->ComputeProbability(3);
  ProbabilityBound actual_ab_cd =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  EXPECT_NEAR(actual_ab_cd.Min(), expected_ab_cd.Min(), 1e-9);
  EXPECT_NEAR(actual_ab_cd.Max(), expected_ab_cd.Max(), 1e-9);

  // Asymmetric sizes (2 codepoints + 1 codepoint, testing both orderings).
  ProbabilityBound expected_ab_e = seg_calc->ComputeProbability(4);
  ProbabilityBound actual_ab_e =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 2});
  EXPECT_NEAR(actual_ab_e.Min(), expected_ab_e.Min(), 1e-9);
  EXPECT_NEAR(actual_ab_e.Max(), expected_ab_e.Max(), 1e-9);

  // Three segments with interleaved codepoints.
  segments->Reset({
      {{'a', 'd'}},
      {{'b', 'e'}},
      {{'c'}},
      {{'a', 'b', 'c', 'd', 'e'}},
  });
  ProbabilityBound expected_all = seg_calc->ComputeProbability(3);
  ProbabilityBound actual_all =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1, 2});
  EXPECT_NEAR(actual_all.Min(), expected_all.Min(), 1e-9);
  EXPECT_NEAR(actual_all.Max(), expected_all.Max(), 1e-9);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_AutoInvalidatesOnMutation) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 50},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},  {{'a', 'd'}, 45},
      {{'b', 'd'}, 17},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
  auto segments = SegmentList::Create({
      Segment{{'a'}},
      Segment{{'b'}},
      Segment{{'c'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  double Pab = 0.70 + 0.60 - 0.40;
  EXPECT_DOUBLE_EQ(seg_calc->ComputeMergedProbability(SegmentSet{0, 1}).Min(),
                   Pab);

  // Mutate segment 0 via AssignMerged: ComputeMergedProbability automatically
  // refreshes segment 0 while keeping segment 1 cached.
  segments->AssignMerged(0, SegmentSet{2}, Segment{{'d'}});
  double Pdb = 0.60 + 0.50 - 0.17;
  EXPECT_DOUBLE_EQ(seg_calc->ComputeMergedProbability(SegmentSet{0, 1}).Min(),
                   Pdb);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_SegmentIndices_ClampedAndWithFeatureTags) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 80}, {{'b', 'b'}, 90}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 10}, {{'a', 'c'}, 10}, {{'b', 'c'}, 10},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  // Cross-segment pair saturation: P(a) + P(b) - P(a, b) = 0.8 + 0.9 - 0.1 >= 1
  auto segments = SegmentList::Create({
      Segment{{'a'}},
      Segment{{'b'}},
      Segment{{'c'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{0, 1}),
            (ProbabilityBound{1.0, 1.0}));
  // Single segment saturation ('c' has P = 1.0).
  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{0, 2}),
            (ProbabilityBound{1.0, 1.0}));

  // Segments with feature tags.
  SubsetDefinition def0{'a'};
  def0.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));

  SubsetDefinition def1{};
  def1.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));

  SubsetDefinition union_def = def0;
  union_def.Union(def1);

  segments->Reset({Segment{def0}, Segment{def1}, Segment{union_def}});

  // expected =
  // (0.8, 0.8) # codepoints only bound
  // (0.001, 0.001) # liga bound
  // (0.001, 0.001) # ccmp bound
  // = (max(0.8, 0.001, 0.001), sum(0.8, 0.001, 0.001)) = (0.8, 0.802)
  ProbabilityBound prob_union = seg_calc->ComputeProbability(2);
  EXPECT_EQ(prob_union, ProbabilityBound(0.8, 0.802));
  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{2}), prob_union);
  ProbabilityBound merged_prob =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  EXPECT_EQ(merged_prob, prob_union);
}

TEST(BigramProbabilityCalculatorTest, BindToSegmentsValidationAndLifetime) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70},
      {{'b', 'b'}, 60},
      {{'c', 'c'}, 100},
      {{'a', 'b'}, 40},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
  auto segments = SegmentList::Create({Segment{{'a'}}, Segment{{'b'}}});

  EXPECT_TRUE(absl::IsInvalidArgument(
      ProbabilityCalculator::BindToSegments(nullptr, segments).status()));
  EXPECT_TRUE(absl::IsInvalidArgument(
      ProbabilityCalculator::BindToSegments(calc, nullptr).status()));

  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);
  calc.reset();
  segments.reset();

  double Pab = 0.70 + 0.60 - 0.40;
  EXPECT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{0.7, 0.7}));
  EXPECT_EQ(seg_calc->ComputeMergedProbability({0, 1}),
            (ProbabilityBound{Pab, Pab}));
}

TEST(ProbabilityBoundTest, ClampsToUnitInterval) {
  EXPECT_EQ((ProbabilityBound{-0.5, 0.5}), (ProbabilityBound{0.0, 0.5}));
  EXPECT_EQ((ProbabilityBound{1.5, 2.0}), (ProbabilityBound{1.0, 1.0}));
  EXPECT_EQ((ProbabilityBound{1.5, 0.8}), (ProbabilityBound{1.0, 1.0}));
  EXPECT_EQ((ProbabilityBound{0.7, 0.3}), (ProbabilityBound{0.7, 0.7}));
  EXPECT_EQ((ProbabilityBound{-0.5, -0.1}), (ProbabilityBound{0.0, 0.0}));
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_ClampsKouniasLowerBoundToOne) {
  UnicodeFrequencies frequencies{
      {{'e', 'e'}, 100},
      {{'a', 'a'}, 45},
      {{'b', 'b'}, 45},
      {{'c', 'c'}, 45},
      {{'d', 'd'}, 45},
      {{'a', 'b'}, 5},
      {{'a', 'c'}, 5},
      {{'a', 'd'}, 5},
      {{'b', 'c'}, 5},
      {{'b', 'd'}, 5},
      {{'c', 'd'}, 5},
  };

  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  SubsetDefinition def_ab_tags{'a', 'b'};
  def_ab_tags.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  SubsetDefinition def_cd_tags{'c', 'd'};
  def_cd_tags.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));

  auto segments = SegmentList::Create({
      Segment{{'a', 'b', 'c', 'd'}},
      Segment{{'a', 'b'}},
      Segment{{'c', 'd'}},
      Segment{def_ab_tags},
      Segment{def_cd_tags},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // max_single = 0.45, max_pair = 0.85, unigram_total - bigram_total = 1.50.
  EXPECT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{1.0, 1.0}));

  ProbabilityBound merged =
      seg_calc->ComputeMergedProbability(SegmentSet{1, 2});
  EXPECT_EQ(merged, (ProbabilityBound{1.0, 1.0}));
  EXPECT_EQ(seg_calc->ComputeMergedProbability(SegmentSet{3, 4}),
            (ProbabilityBound{1.0, 1.0}));

  // Conjunction with three clamped [1.0, 1.0] clauses and a 0.001 clause must
  // stay bounded at 0.001 rather than overflowing above min_of_maxes.
  ProbabilityBound conj = seg_calc->ComputeConjunctiveProbability(
      {merged, merged, merged, ProbabilityBound{0.001, 0.001}});
  EXPECT_NEAR(conj.Min(), 0.001, 1e-12);
  EXPECT_DOUBLE_EQ(conj.Max(), 0.001);
  EXPECT_LE(conj.Min(), conj.Max());
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_DawsonSankoffLowerBound) {
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 100}, {{'a', 'a'}, 20}, {{'b', 'b'}, 20}, {{'c', 'c'}, 20},
        {{'d', 'd'}, 20},  {{'e', 'e'}, 20}, {{'f', 'f'}, 20}, {{'g', 'g'}, 20},
        {{'h', 'h'}, 20},  {{'i', 'i'}, 20}, {{'j', 'j'}, 20}, {{'k', 'k'}, 20},
        {{'l', 'l'}, 20},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'}},
        Segment{{'a', 'b', 'c', 'd', 'e', 'f'}},
        Segment{{'g', 'h', 'i', 'j', 'k', 'l'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    // B = 12 * 0.2 = 2.40, C = 66 * 0.04 = 2.64 => B - C = -0.24 < 0 and
    // max_pair = 0.36, whereas Dawson-Sankoff gives rho = floor(2C/B) = 2 (k = 3)
    // and 2 * (2.40 - 2.64 / 3) / 4 = 0.76.
    ProbabilityBound b = seg_calc->ComputeProbability(0);
    EXPECT_NEAR(b.Min(), 0.76, 1e-12);
    EXPECT_DOUBLE_EQ(b.Max(), 1.0);

    ProbabilityBound merged =
        seg_calc->ComputeMergedProbability(SegmentSet{1, 2});
    EXPECT_NEAR(merged.Min(), b.Min(), 1e-12);
    EXPECT_DOUBLE_EQ(merged.Max(), b.Max());
  }

  // Kounias (1968) Section 2 numerical Example 1 (k = 1 special case).
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 100},
        {{'a', 'a'}, 50},
        {{'b', 'b'}, 40},
        {{'c', 'c'}, 30},
        {{'a', 'b'}, 0},
        {{'a', 'c'}, 25},
        {{'b', 'c'}, 5},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'c'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    ProbabilityBound b = seg_calc->ComputeProbability(0);
    EXPECT_NEAR(b.Min(), 0.9, 1e-12);
    EXPECT_NEAR(b.Max(), 0.9, 1e-12);
  }
}

TEST(BigramProbabilityCalculatorTest,
     ComputeProbability_LeaveOneOutDawsonSankoffTightening) {
  // 1) Realizable 20-outcome distribution:
  //    3x{a,b,d}, 3x{a,c,d}, 3x{b,c,d}, 2x{a}, 2x{b}, 2x{c}, 5x{}.
  //    Full-set Dawson-Sankoff on {a,b,c,d} is 0.65, whereas leave-one-out (-d)
  //    recovers the exact probability 0.75.
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 20}, {{'a', 'a'}, 8}, {{'b', 'b'}, 8}, {{'c', 'c'}, 8},
        {{'d', 'd'}, 9},  {{'a', 'b'}, 3}, {{'a', 'c'}, 3}, {{'b', 'c'}, 3},
        {{'a', 'd'}, 6},  {{'b', 'd'}, 6}, {{'c', 'd'}, 6},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'c'}},
        Segment{{'d'}},
        Segment{{'a', 'b'}},
        Segment{{'c', 'd'}},
        Segment{{'a', 'b', 'c', 'd'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    ProbabilityBound expected = seg_calc->ComputeProbability(4);
    EXPECT_NEAR(expected.Min(), 0.75, 1e-12);
    EXPECT_NEAR(expected.Max(), 0.75, 1e-12);

    ProbabilityBound merged_01 =
        seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
    EXPECT_NEAR(merged_01.Min(), 0.75, 1e-12);
    EXPECT_NEAR(merged_01.Max(), 0.75, 1e-12);

    ProbabilityBound merged_23 =
        seg_calc->ComputeMergedProbability(SegmentSet{2, 3});
    EXPECT_NEAR(merged_23.Min(), 0.75, 1e-12);
    EXPECT_NEAR(merged_23.Max(), 0.75, 1e-12);
  }

  // 2) Realizable 15-outcome distribution (same non-empty outcomes as above):
  //    Full-set Dawson-Sankoff on {a,b,c,d} is 13/15, whereas leave-one-out
  //    (-d) recovers exact saturation 1.0.
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 15}, {{'a', 'a'}, 8}, {{'b', 'b'}, 8}, {{'c', 'c'}, 8},
        {{'d', 'd'}, 9},  {{'a', 'b'}, 3}, {{'a', 'c'}, 3}, {{'b', 'c'}, 3},
        {{'a', 'd'}, 6},  {{'b', 'd'}, 6}, {{'c', 'd'}, 6},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'c'}},
        Segment{{'d'}},
        Segment{{'a', 'b', 'c', 'd'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    ProbabilityBound expected = seg_calc->ComputeProbability(2);
    EXPECT_DOUBLE_EQ(expected.Min(), 1.0);
    EXPECT_DOUBLE_EQ(expected.Max(), 1.0);

    ProbabilityBound merged =
        seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
    EXPECT_DOUBLE_EQ(merged.Min(), 1.0);
    EXPECT_DOUBLE_EQ(merged.Max(), 1.0);
  }

  // 3) Zero-residual star graph: 6 pairwise-disjoint leaves (P=0.1) inside
  //    center d (P=0.6) across 100 outcomes. Different summation orders between
  //    bigram_total and partial_totals[d] make bigram_total - partial_totals[d]
  //    slightly negative (~ -1.1e-16), which must be clamped to 0.0 instead of
  //    yielding k = 0 and +inf.
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 100}, {{'a', 'a'}, 10}, {{'b', 'b'}, 10}, {{'c', 'c'}, 10},
        {{'d', 'd'}, 60},  {{'e', 'e'}, 10}, {{'f', 'f'}, 10}, {{'g', 'g'}, 10},
        {{'a', 'd'}, 10},  {{'b', 'd'}, 10}, {{'c', 'd'}, 10},
        {{'d', 'e'}, 10},  {{'d', 'f'}, 10}, {{'d', 'g'}, 10},
        // Explicit zeros so missing leaf pairs don't fall back to p1 * p2.
        {{'a', 'b'}, 0},   {{'a', 'c'}, 0},  {{'a', 'e'}, 0},  {{'a', 'f'}, 0},
        {{'a', 'g'}, 0},   {{'b', 'c'}, 0},  {{'b', 'e'}, 0},  {{'b', 'f'}, 0},
        {{'b', 'g'}, 0},   {{'c', 'e'}, 0},  {{'c', 'f'}, 0},  {{'c', 'g'}, 0},
        {{'e', 'f'}, 0},   {{'e', 'g'}, 0},  {{'f', 'g'}, 0},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'd'}},
        Segment{{'c', 'e', 'f', 'g'}},
        Segment{{'a', 'b', 'c', 'd', 'e', 'f', 'g'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    // Run ComputeMergedProbability({0, 1}) on cold cache first so it executes
    // the cross-segment accumulation order that triggers negative FP residual.
    ProbabilityBound merged =
        seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
    EXPECT_NEAR(merged.Min(), 0.6, 1e-12);
    EXPECT_NEAR(merged.Max(), 0.6, 1e-12);

    ProbabilityBound direct = seg_calc->ComputeProbability(2);
    EXPECT_NEAR(direct.Min(), 0.6, 1e-12);
    EXPECT_NEAR(direct.Max(), 0.6, 1e-12);
  }
}

TEST(
    BigramProbabilityCalculatorTest,
    ComputeMergedProbability_MatchesComputeProbabilityAndIsPartitionIndependent) {
  // Realizable 20-outcome distribution with two identical redundant outcomes
  // (d == e): 3x{a,b,d,e}, 3x{a,c,d,e}, 3x{b,c,d,e}, 2x{a}, 2x{b}, 2x{c}, 5x{}.
  UnicodeFrequencies frequencies{
      {{'z', 'z'}, 20},
      {{'a', 'a'}, 8},
      {{'b', 'b'}, 8},
      {{'c', 'c'}, 8},
      {{'d', 'd'}, 9},
      {{'e', 'e'}, 9},
      {{'a', 'b'}, 3},
      {{'a', 'c'}, 3},
      {{'b', 'c'}, 3},
      {{'a', 'd'}, 6},
      {{'b', 'd'}, 6},
      {{'c', 'd'}, 6},
      {{'a', 'e'}, 6},
      {{'b', 'e'}, 6},
      {{'c', 'e'}, 6},
      {{'d', 'e'}, 9},
  };
  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments = SegmentList::Create({
      Segment{{'a', 'b', 'c'}},
      Segment{{'d', 'e'}},
      Segment{{'a', 'b', 'd'}},
      Segment{{'c', 'e'}},
      Segment{{'a', 'b', 'c', 'd', 'e'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // {a,b,c} alone has [0.75, 0.90], while adding two redundant elements {d,e}
  // yields [0.65, 0.75].
  ProbabilityBound expected = seg_calc->ComputeProbability(4);
  EXPECT_NEAR(expected.Min(), 0.65, 1e-12);
  EXPECT_NEAR(expected.Max(), 0.75, 1e-12);

  ProbabilityBound merged_01 =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  EXPECT_NEAR(merged_01.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(merged_01.Max(), expected.Max(), 1e-12);

  // Cache hit via a different partition of the same codepoints must match too.
  ProbabilityBound merged_23 =
      seg_calc->ComputeMergedProbability(SegmentSet{2, 3});
  EXPECT_NEAR(merged_23.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(merged_23.Max(), expected.Max(), 1e-12);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_NonMonotoneKouniasSaturationMatchesUnion) {
  // Realizable 15-outcome distribution with d == e:
  // 3x{a,b,d,e}, 3x{a,c,d,e}, 3x{b,c,d,e}, 2x{a}, 2x{b}, 2x{c}.
  UnicodeFrequencies frequencies{
      {{'z', 'z'}, 15},
      {{'a', 'a'}, 8},
      {{'b', 'b'}, 8},
      {{'c', 'c'}, 8},
      {{'d', 'd'}, 9},
      {{'e', 'e'}, 9},
      {{'a', 'b'}, 3},
      {{'a', 'c'}, 3},
      {{'b', 'c'}, 3},
      {{'a', 'd'}, 6},
      {{'b', 'd'}, 6},
      {{'c', 'd'}, 6},
      {{'a', 'e'}, 6},
      {{'b', 'e'}, 6},
      {{'c', 'e'}, 6},
      {{'d', 'e'}, 9},
  };
  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  auto segments = SegmentList::Create({
      Segment{{'a', 'b', 'c'}},
      Segment{{'d', 'e'}},
      Segment{{'a', 'b', 'c', 'd', 'e'}},
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // {a,b,c} saturates via Dawson-Sankoff (B - C = 1.0), not via max_single or
  // max_pair (13/15), whereas {a,b,c,d,e} is [13/15, 1.0].
  EXPECT_EQ(seg_calc->ComputeProbability(0), (ProbabilityBound{1.0, 1.0}));

  ProbabilityBound expected = seg_calc->ComputeProbability(2);
  EXPECT_NEAR(expected.Min(), 13.0 / 15.0, 1e-12);
  EXPECT_NEAR(expected.Max(), 1.0, 1e-12);

  ProbabilityBound merged =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  EXPECT_NEAR(merged.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(merged.Max(), expected.Max(), 1e-12);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_OverlappingSegmentsMatchesUnion) {
  UnicodeFrequencies frequencies{
      {{'z', 'z'}, 100},
      {{'a', 'a'}, 40},
      {{'b', 'b'}, 50},
      {{'c', 'c'}, 30},
      {{'a', 'b'}, 20},
      {{'a', 'c'}, 10},
      {{'b', 'c'}, 15},
  };
  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

  SubsetDefinition def_ab_liga{'a', 'b'};
  def_ab_liga.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  SubsetDefinition def_bc_c2sc{'b', 'c'};
  def_bc_c2sc.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));
  SubsetDefinition def_abc_tags{'a', 'b', 'c'};
  def_abc_tags.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  def_abc_tags.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));

  auto segments = SegmentList::Create({
      Segment{{'a', 'b'}},       // 0 (overlaps 1 on 'b')
      Segment{{'b', 'c'}},       // 1
      Segment{{'a'}},            // 2 (disjoint from 3)
      Segment{{'b', 'c'}},       // 3
      Segment{{'a', 'b', 'c'}},  // 4
      Segment{def_ab_liga},      // 5
      Segment{def_bc_c2sc},      // 6
      Segment{def_abc_tags},     // 7
  });
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  // Evaluate overlapping segments first on a cold cache so any double-counting
  // would also poison cache_[{'a', 'b', 'c'}].
  ProbabilityBound overlapping =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  ProbabilityBound expected = seg_calc->ComputeProbability(4);
  EXPECT_NEAR(overlapping.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(overlapping.Max(), expected.Max(), 1e-12);

  // Cache hit via disjoint partition must match the true union.
  ProbabilityBound disjoint_cached =
      seg_calc->ComputeMergedProbability(SegmentSet{2, 3});
  EXPECT_NEAR(disjoint_cached.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(disjoint_cached.Max(), expected.Max(), 1e-12);

  // Overlapping segments with feature tags must preserve tags too.
  ProbabilityBound overlapping_tagged =
      seg_calc->ComputeMergedProbability(SegmentSet{5, 6});
  ProbabilityBound expected_tagged = seg_calc->ComputeProbability(7);
  EXPECT_NEAR(overlapping_tagged.Min(), expected_tagged.Min(), 1e-12);
  EXPECT_NEAR(overlapping_tagged.Max(), expected_tagged.Max(), 1e-12);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMinMergedProbability_IsMonotoneUnderUnion) {
  // 1) Non-monotone Dawson-Sankoff case (20-outcome distribution with d == e):
  //    {a,b,c} has Min() = 0.75, while {a,b,c,d,e} has Min() = 0.65 (Value = 0.70).
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 20}, {{'a', 'a'}, 8}, {{'b', 'b'}, 8}, {{'c', 'c'}, 8},
        {{'d', 'd'}, 9},  {{'e', 'e'}, 9}, {{'a', 'b'}, 3}, {{'a', 'c'}, 3},
        {{'b', 'c'}, 3},  {{'a', 'd'}, 6}, {{'b', 'd'}, 6}, {{'c', 'd'}, 6},
        {{'a', 'e'}, 6},  {{'b', 'e'}, 6}, {{'c', 'e'}, 6}, {{'d', 'e'}, 9},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'c'}},
        Segment{{'d', 'e'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    EXPECT_NEAR(seg_calc->ComputeProbability(0).Min(), 0.75, 1e-12);
    EXPECT_NEAR(seg_calc->ComputeMinMergedProbability(0), 0.65, 1e-12);
    ProbabilityBound merged =
        seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
    EXPECT_NEAR(merged.Min(), 0.65, 1e-12);
    EXPECT_LE(seg_calc->ComputeMinMergedProbability(0), merged.Min());
    EXPECT_LE(seg_calc->ComputeMinMergedProbability(0), merged.Value());
  }

  // 2) Non-monotone Kounias saturation case (15-outcome distribution with d == e):
  //    {a,b,c} saturates via Dawson-Sankoff to [1.0, 1.0], whereas
  //    {a,b,c,d,e} is [13/15, 1.0].
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 15}, {{'a', 'a'}, 8}, {{'b', 'b'}, 8}, {{'c', 'c'}, 8},
        {{'d', 'd'}, 9},  {{'e', 'e'}, 9}, {{'a', 'b'}, 3}, {{'a', 'c'}, 3},
        {{'b', 'c'}, 3},  {{'a', 'd'}, 6}, {{'b', 'd'}, 6}, {{'c', 'd'}, 6},
        {{'a', 'e'}, 6},  {{'b', 'e'}, 6}, {{'c', 'e'}, 6}, {{'d', 'e'}, 9},
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
    auto segments = SegmentList::Create({
        Segment{{'a', 'b', 'c'}},
        Segment{{'d', 'e'}},
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    EXPECT_DOUBLE_EQ(seg_calc->ComputeProbability(0).Min(), 1.0);
    EXPECT_NEAR(seg_calc->ComputeMinMergedProbability(0), 13.0 / 15.0, 1e-12);
    ProbabilityBound merged =
        seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
    EXPECT_NEAR(merged.Min(), 13.0 / 15.0, 1e-12);
    EXPECT_LE(seg_calc->ComputeMinMergedProbability(0), merged.Min());
  }

  // 3) Monotone saturation (empty, max_single >= 1.0, max_pair >= 1.0),
  //    feature tags, and automatic invalidation on segment mutation.
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 10000},
        {{'x', 'x'}, 10000},  // single = 1.0
        {{'y', 'y'}, 6000},
        {{'w', 'w'}, 5000},
        {{'y', 'w'}, 1000},   // pair = 0.6 + 0.5 - 0.1 = 1.0
        {{'k', 'k'}, 1},      // 0.0001 (< feature tag probability 0.001)
    };
    auto calc =
        std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));

    SubsetDefinition tagged{'k'};
    tagged.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));

    auto segments = SegmentList::Create({
        Segment{{}},          // 0: empty
        Segment{{'x'}},       // 1: max_single >= 1.0
        Segment{{'y', 'w'}},  // 2: max_pair >= 1.0
        Segment{tagged},      // 3: feature tag sets lower bound (0.001)
    });
    auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

    EXPECT_DOUBLE_EQ(seg_calc->ComputeMinMergedProbability(0), 1.0);
    EXPECT_DOUBLE_EQ(seg_calc->ComputeMinMergedProbability(1), 1.0);
    EXPECT_DOUBLE_EQ(seg_calc->ComputeMinMergedProbability(2), 1.0);
    EXPECT_DOUBLE_EQ(seg_calc->ComputeMinMergedProbability(3), 0.001);

    segments->Set(3, Segment{{'x'}});
    EXPECT_DOUBLE_EQ(seg_calc->ComputeMinMergedProbability(3), 1.0);
  }
}

TEST(BigramProbabilityCalculatorTest, ClearCache) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 10},
      {{'b', 'b'}, 20},
      {{'c', 'c'}, 5},
      {{'z', 'z'}, 100},
      {{'a', 'b'}, 4},
      {{'a', 'c'}, 2},
  };
  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(frequencies));
  EXPECT_EQ(calc->CacheSize(), 0);

  auto segments = SegmentList::Create({Segment{{'a'}}, Segment{{'b'}}, Segment{{'c'}}});
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  ProbabilityBound merged =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  ProbabilityBound subset =
      calc->ComputeProbability(SubsetDefinition{'a', 'c'});
  EXPECT_GT(calc->CacheSize(), 0);

  calc->ClearCache();
  EXPECT_EQ(calc->CacheSize(), 0);

  // Recomputing after clearing produces identical results and repopulates cache.
  ProbabilityBound merged_after =
      seg_calc->ComputeMergedProbability(SegmentSet{0, 1});
  ProbabilityBound subset_after =
      calc->ComputeProbability(SubsetDefinition{'a', 'c'});
  EXPECT_DOUBLE_EQ(merged_after.Min(), merged.Min());
  EXPECT_DOUBLE_EQ(merged_after.Max(), merged.Max());
  EXPECT_DOUBLE_EQ(subset_after.Min(), subset.Min());
  EXPECT_DOUBLE_EQ(subset_after.Max(), subset.Max());
  EXPECT_GT(calc->CacheSize(), 0);
}

TEST(BigramProbabilityCalculatorTest, ComputeConjunctiveClauseProbability) {
  UnicodeFrequenciesBuilder builder;
  builder.Add(1, 1, 10000);
  for (uint32_t cp = 10; cp < 25; ++cp) {
    builder.Add(cp, cp, 500 + (cp - 10) * 150);
  }
  for (uint32_t a = 10; a < 25; ++a) {
    for (uint32_t b = a + 1; b < 25; ++b) {
      if ((a + b) % 2 == 0) {
        builder.Add(a, b, 50 + ((a * 7 + b * 11) % 300));
      }
    }
  }
  auto calc =
      std::make_shared<BigramProbabilityCalculator>(std::move(builder).Build());

  std::vector<Segment> seg_vec;
  for (uint32_t i = 0; i < 15; ++i) {
    seg_vec.push_back(Segment{{10 + i}});
  }
  auto segments = SegmentList::Create(std::move(seg_vec));
  auto seg_calc = *ProbabilityCalculator::BindToSegments(calc, segments);

  auto reference_conjunctive = [&](absl::Span<const SegmentSet> clauses) {
    std::vector<ProbabilityBound> bounds;
    bounds.reserve(clauses.size());
    for (const SegmentSet& clause : clauses) {
      SubsetDefinition union_def;
      for (uint32_t s : clause) {
        union_def.Union(segments->at(s).Definition());
      }
      bounds.push_back(calc->ComputeProbability(union_def));
    }
    return calc->ComputeConjunctiveProbability(bounds);
  };

  // Empty clauses list -> (1.0, 1.0).
  auto empty_res = seg_calc->ComputeConjunctiveClauseProbability({});
  ASSERT_TRUE(empty_res.ok());
  EXPECT_EQ(*empty_res, ProbabilityBound(1.0, 1.0));

  // Empty inner clause -> error.
  std::vector<SegmentSet> bad_clauses = {SegmentSet{0}, SegmentSet{}};
  EXPECT_FALSE(seg_calc->ComputeConjunctiveClauseProbability(bad_clauses).ok());

  // Single clause (size 1 and size > 1).
  std::vector<SegmentSet> single_unit = {SegmentSet{0}};
  auto single_unit_res =
      seg_calc->ComputeConjunctiveClauseProbability(single_unit);
  ASSERT_TRUE(single_unit_res.ok());
  EXPECT_EQ(*single_unit_res, seg_calc->ComputeProbability(0));

  std::vector<SegmentSet> single_multi = {
      SegmentSet{0, 1, 2, 3, 4, 5, 6, 7, 8}};
  auto single_multi_res =
      seg_calc->ComputeConjunctiveClauseProbability(single_multi);
  ASSERT_TRUE(single_multi_res.ok());
  ProbabilityBound expected_single = reference_conjunctive(single_multi);
  EXPECT_NEAR(single_multi_res->Min(), expected_single.Min(), 1e-12);
  EXPECT_NEAR(single_multi_res->Max(), expected_single.Max(), 1e-12);

  // Multi-clause conjunctive query without shared base (clause skipping path).
  std::vector<SegmentSet> disjoint_clauses = {
      {0}, {1, 2, 3}, {4, 5, 6, 7}, {8, 9, 10}};
  auto disjoint_res =
      seg_calc->ComputeConjunctiveClauseProbability(disjoint_clauses);
  ASSERT_TRUE(disjoint_res.ok());
  ProbabilityBound expected_disjoint = reference_conjunctive(disjoint_clauses);
  EXPECT_NEAR(disjoint_res->Min(), expected_disjoint.Min(), 1e-12);
  EXPECT_NEAR(disjoint_res->Max(), expected_disjoint.Max(), 1e-12);

  // Multi-clause conjunctive query with shared base (delegated to
  // BigramSharedBaseEvaluator).
  std::vector<SegmentSet> shared_clauses = {
      {0, 1, 2, 3, 4, 5, 6, 7, 8, 10},
      {0, 1, 2, 3, 4, 5, 6, 7, 8, 11},
      {0, 1, 2, 3, 4, 5, 6, 7, 9, 10},
      {0, 1, 2, 3, 4, 5, 6, 7, 9, 11},
  };
  auto shared_res =
      seg_calc->ComputeConjunctiveClauseProbability(shared_clauses);
  ASSERT_TRUE(shared_res.ok());
  ProbabilityBound expected_shared = reference_conjunctive(shared_clauses);
  EXPECT_NEAR(shared_res->Min(), expected_shared.Min(), 1e-12);
  EXPECT_NEAR(shared_res->Max(), expected_shared.Max(), 1e-12);
}

}  // namespace ift::freq
