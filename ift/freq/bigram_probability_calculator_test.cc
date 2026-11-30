#include "ift/freq/bigram_probability_calculator.h"

#include "gtest/gtest.h"
#include "ift/common/int_set.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/subset_definition.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/unicode_frequencies.h"

using ift::common::SegmentSet;
using ift::encoder::Segment;
using ift::encoder::SubsetDefinition;

namespace ift::freq {

TEST(BigramProbabilityCalculatorTest, ComputeProbability) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 50},

      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},  {{'a', 'd'}, 45},
      {{'b', 'd'}, 17},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));

  std::vector<Segment> segments = {
    {{'a'}},
    {{'b'}},
    {{'c'}},
    {{'a', 'b'}},
    {{'a', 'b', 'd'}},
    {{}},
  };
  calc.ResetSegmentProbabilities(6);

  ASSERT_EQ(calc.ComputeProbability(segments, 5), (ProbabilityBound{1, 1}));

  ASSERT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.7, 0.7}));
  ASSERT_EQ(calc.ComputeProbability(segments, 1), (ProbabilityBound{0.6, 0.6}));
  ASSERT_EQ(calc.ComputeProbability(segments, 2), (ProbabilityBound{1.0, 1.0}));

  double Pab = 0.70 + 0.60 - 0.40;  // 0.9
  ASSERT_EQ(calc.ComputeProbability(segments, 3), (ProbabilityBound{Pab, Pab}));

  double Pbd = 0.60 + 0.50 - 0.17;
  double Pabd_upper =
      0.70 + 0.60 + 0.50 - 0.40 - 0.45;  // sum(Pi) - P(a and b) - P(a and d)
  auto b = calc.ComputeProbability(segments, 4);
  ASSERT_DOUBLE_EQ(b.Min(), Pbd);
  ASSERT_DOUBLE_EQ(b.Max(), Pabd_upper);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_Cached) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  std::vector<Segment> segments = {
    {{'a', 'b'}},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));
  calc.ResetSegmentProbabilities(1);

  // Call once to populate cache
  calc.ComputeProbability(segments, 0);

  // Call again to use cache
  double Pab = 0.70 + 0.60 - 0.40;
  ASSERT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{Pab, Pab}));
}

TEST(BigramProbabilityCalculatorTest, ComputeMergedProbability) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},

      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));

  std::vector<Segment> segments {
    {{'a'}},
    {{'b'}},
  };
  calc.ResetSegmentProbabilities(2);

  double Pab = 0.70 + 0.60 - 0.40;
  ASSERT_EQ(calc.ComputeMergedProbability(segments, {0, 1}),
            (ProbabilityBound{Pab, Pab}));
}

TEST(BigramProbabilityCalculatorTest, ComputeMergedProbability_Complex) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 55},
      {{'e', 'e'}, 65}, {{'a', 'b'}, 40}, {{'a', 'c'}, 50},  {{'b', 'c'}, 60},
      {{'a', 'd'}, 30}, {{'b', 'd'}, 20}, {{'c', 'd'}, 35},  {{'a', 'e'}, 5},
      {{'b', 'e'}, 10}, {{'c', 'e'}, 15}, {{'d', 'e'}, 20},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));

  std::vector<Segment> segments = {
    {{'a', 'b'}},
    {{'c', 'd'}},
    {{'a', 'b', 'c', 'd'}},
  };
  calc.ResetSegmentProbabilities(3);

  ProbabilityBound expected = calc.ComputeProbability(segments, 2);
  ASSERT_EQ(calc.ComputeMergedProbability(segments, {0, 1}), expected);

  expected = calc.ComputeProbability(segments, 0);
  ASSERT_EQ(calc.ComputeMergedProbability(segments, {0}), expected);

  segments = {
    {{'a', 'd'}},
    {{'b', 'e'}},
    {{'c'}},
    {{'a', 'b', 'c', 'd', 'e'}},
  };

  calc.ResetSegmentProbabilities(4);
  expected = calc.ComputeProbability(segments, 3);
  Segment s3{{'a', 'd'}};
  Segment s4{{'b', 'e'}};
  Segment s5{{'c'}};
  ProbabilityBound actual = calc.ComputeMergedProbability(segments, {0, 1, 2});
  ASSERT_NEAR(actual.Min(), expected.Min(), 1e-9);
  ASSERT_NEAR(actual.Max(), expected.Max(), 1e-9);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_Clamped) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 10}, {{'b', 'b'}, 20}, {{'c', 'c'}, 100},

      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  std::vector<Segment> segments = {
    {{'a', 'b'}}
  };

  BigramProbabilityCalculator calc(std::move(frequencies));
  calc.ResetSegmentProbabilities(1);

  auto b = calc.ComputeProbability(segments, 0);
  ASSERT_DOUBLE_EQ(b.Min(), 0.2);  // P(b) sets a lower bound in this case
  ASSERT_DOUBLE_EQ(b.Max(), 0.2);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_ClampedUpper) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 80}, {{'b', 'b'}, 90}, {{'c', 'c'}, 100},

      {{'a', 'b'}, 10}, {{'a', 'c'}, 10}, {{'b', 'c'}, 10},
  };

  std::vector<Segment> segments = {
    {{'a', 'b'}}
  };

  BigramProbabilityCalculator calc(std::move(frequencies));
  calc.ResetSegmentProbabilities(1);

  auto b = calc.ComputeProbability(segments, 0);
  ASSERT_DOUBLE_EQ(b.Min(), 1.0);  // P(b) sets a lower bound in this case
  ASSERT_DOUBLE_EQ(b.Max(), 1.0);
}

TEST(BigramProbabilityCalculatorTest, ComputeProbability_WithLayoutTags) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70},
      {{'c', 'c'}, 100},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));

  SubsetDefinition def;
  def.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));

  std::vector<Segment> segments {
    {{def}},
  };
  calc.ResetSegmentProbabilities(1);

  // P(liga) = 0.001
  // Codepoints are empty, so codepoints_bound = {0, 0}
  // Combined: Lower = max(0, 0.001) = 0.001
  //           Upper = min(1.0, 0 + 0.001) = 0.001
  ASSERT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.001, 0.001}));

  // Add another tag
  def.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));
  segments = {
    {{def}},
  };
  calc.ResetSegmentProbabilities(1);

  // P(ccmp) = 0.001
  // Combined tags probability:
  // features_min = 0.001
  // features_sum = 0.002
  // Lower = max(0, 0.001) = 0.001
  // Upper = min(1.0, 0 + 0.002) = 0.002
  ASSERT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.001, 0.002}));

  // Add a codepoint
  def.codepoints.insert('a');
  segments = {
    {{def}},
  };
  calc.ResetSegmentProbabilities(1);
  // P(a) = 0.7
  // codepoints_bound = {0.7, 0.7}
  // Lower = max(0.7, 0.001) = 0.7
  // Upper = min(1.0, 0.7 + 0.002) = 0.702
  ASSERT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.7, 0.702}));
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

  BigramProbabilityCalculator calc(std::move(frequencies), 2);
  std::vector<Segment> segments = {
    {{'a'}},
    {{'b'}},
    {{'c'}},
  };
  calc.ResetSegmentProbabilities(3);

  calc.ComputeProbability(segments, 0);
  calc.ComputeProbability(segments, 1);
  // Third entry will cause evicition
  calc.ComputeProbability(segments, 2);
  // Recompute evicted entry
  ASSERT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.7, 0.7}));
}

TEST(BigramProbabilityCalculatorTest, SegmentCache) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));
  calc.ResetSegmentProbabilities(3);

  std::vector<Segment> segments {{{'a'}}};
  // Populate segment 0 with def_a (prob 0.7)
  EXPECT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.7, 0.7}));
  segments[0] = {{'b'}};

  // Requesting segment 0 with def_b returns cached value for segment 0 (0.7)
  EXPECT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.7, 0.7}));

  // Invalidate segment 0
  calc.InvalidateSegmentProbabilities({0});
  EXPECT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{0.6, 0.6}));

  // Test Span/SegmentSet overload of ComputeMergedProbability
  segments = {Segment{{'a'}}, Segment{{'b'}}, Segment{{'c'}}};
  calc.ResetSegmentProbabilities(3);
  double Pab = 0.70 + 0.60 - 0.40;
  EXPECT_EQ(
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1}),
      (ProbabilityBound{Pab, Pab}));
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_SegmentIndices_Complex) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 55},
      {{'e', 'e'}, 65}, {{'a', 'b'}, 40}, {{'a', 'c'}, 50},  {{'b', 'c'}, 60},
      {{'a', 'd'}, 30}, {{'b', 'd'}, 20}, {{'c', 'd'}, 35},  {{'a', 'e'}, 5},
      {{'b', 'e'}, 10}, {{'c', 'e'}, 15}, {{'d', 'e'}, 20},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));

  std::vector<Segment> segments = {
      {{'a', 'b'}},
      {{'c', 'd'}},
      {{'e'}},
      {{'a', 'b', 'c', 'd'}},
      {{'a', 'b', 'e'}},
  };
  calc.ResetSegmentProbabilities(segments.size());

  // Empty segment set returns [1.0, 1.0].
  EXPECT_EQ(calc.ComputeMergedProbability(segments, SegmentSet{}),
            (ProbabilityBound{1.0, 1.0}));

  // Single segment delegates to ComputeProbability.
  ProbabilityBound expected_single =
      calc.ComputeProbability(segments, 0);
  EXPECT_EQ(calc.ComputeMergedProbability(segments, SegmentSet{0}),
            expected_single);

  // Two multi-codepoint segments.
  ProbabilityBound expected_ab_cd =
      calc.ComputeProbability(segments, 3);
  ProbabilityBound actual_ab_cd =
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
  EXPECT_NEAR(actual_ab_cd.Min(), expected_ab_cd.Min(), 1e-9);
  EXPECT_NEAR(actual_ab_cd.Max(), expected_ab_cd.Max(), 1e-9);

  // Asymmetric sizes (2 codepoints + 1 codepoint, testing both orderings).
  ProbabilityBound expected_ab_e = calc.ComputeProbability(segments, 4);
  ProbabilityBound actual_ab_e =
      calc.ComputeMergedProbability(segments, SegmentSet{0, 2});
  EXPECT_NEAR(actual_ab_e.Min(), expected_ab_e.Min(), 1e-9);
  EXPECT_NEAR(actual_ab_e.Max(), expected_ab_e.Max(), 1e-9);

  // Three segments with interleaved codepoints.
  segments = {
      {{'a', 'd'}},
      {{'b', 'e'}},
      {{'c'}},
      {{'a', 'b', 'c', 'd', 'e'}},
  };
  calc.ResetSegmentProbabilities(segments.size());
  ProbabilityBound expected_all =
      calc.ComputeProbability(segments, 3);
  ProbabilityBound actual_all =
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1, 2});
  EXPECT_NEAR(actual_all.Min(), expected_all.Min(), 1e-9);
  EXPECT_NEAR(actual_all.Max(), expected_all.Max(), 1e-9);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_UsesCachedIntermediates) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 70}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100}, {{'d', 'd'}, 50},
      {{'a', 'b'}, 40}, {{'a', 'c'}, 50}, {{'b', 'c'}, 60},  {{'a', 'd'}, 45},
      {{'b', 'd'}, 17},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));
  std::vector<Segment> segments = {
      {{'a'}},
      {{'b'}},
  };
  calc.ResetSegmentProbabilities(segments.size());

  double Pab = 0.70 + 0.60 - 0.40;
  EXPECT_DOUBLE_EQ(
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1})
          .Min(),
      Pab);

  // Mutate segment 0 without invalidating: ComputeMergedProbability should
  // continue using the cached intermediates for segment 0 ('a').
  segments[0] = Segment{{'d'}};
  EXPECT_DOUBLE_EQ(
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1})
          .Min(),
      Pab);
}

TEST(BigramProbabilityCalculatorTest,
     ComputeMergedProbability_SegmentIndices_ClampedAndWithFeatureTags) {
  UnicodeFrequencies frequencies{
      {{'a', 'a'}, 80}, {{'b', 'b'}, 90}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 10}, {{'a', 'c'}, 10}, {{'b', 'c'}, 10},
  };

  BigramProbabilityCalculator calc(std::move(frequencies));

  // Cross-segment pair saturation: P(a) + P(b) - P(a, b) = 0.8 + 0.9 - 0.1 >= 1
  std::vector<Segment> segments = {
      Segment{{'a'}},
      Segment{{'b'}},
      Segment{{'c'}},
  };
  calc.ResetSegmentProbabilities(segments.size());

  EXPECT_EQ(
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1}),
      (ProbabilityBound{1.0, 1.0}));
  // Single segment saturation ('c' has P = 1.0).
  EXPECT_EQ(
      calc.ComputeMergedProbability(segments, SegmentSet{0, 2}),
      (ProbabilityBound{1.0, 1.0}));

  // Segments with feature tags.
  SubsetDefinition def0 {'a'};
  def0.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));

  SubsetDefinition def1 {};
  def1.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));

  SubsetDefinition union_def;
  union_def = def0;
  union_def.Union(def1);

  segments = {{def0}, {def1}, {union_def}};
  calc.ResetSegmentProbabilities(segments.size());

  // expected =
  // (0.8, 0.8) # codepoints only bound
  // (0.001, 0.001) # liga bound
  // (0.001, 0.001) # ccmp bound
  // = (max(0.8, 0.001, 0.001), sum(0.8, 0.001, 0.001)) = (0.8, 0.802)
  ProbabilityBound prob_union = calc.ComputeProbability(segments, 2);
  EXPECT_EQ(prob_union, ProbabilityBound(0.8, 0.802));
  EXPECT_EQ(
      calc.ComputeMergedProbability(segments, SegmentSet{2}),
      prob_union);
  ProbabilityBound merged_prob = calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
  EXPECT_EQ(
      merged_prob,
      prob_union);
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

  BigramProbabilityCalculator calc(std::move(frequencies));

  SubsetDefinition def_ab_tags{'a', 'b'};
  def_ab_tags.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  SubsetDefinition def_cd_tags{'c', 'd'};
  def_cd_tags.feature_tags.insert(HB_TAG('c', 'c', 'm', 'p'));

  std::vector<Segment> segments = {
      {{'a', 'b', 'c', 'd'}},
      {{'a', 'b'}},
      {{'c', 'd'}},
      {{def_ab_tags}},
      {{def_cd_tags}},
  };
  calc.ResetSegmentProbabilities(segments.size());

  // max_single = 0.45, max_pair = 0.85, unigram_total - bigram_total = 1.50.
  EXPECT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{1.0, 1.0}));

  ProbabilityBound merged = calc.ComputeMergedProbability(segments, SegmentSet{1, 2});
  EXPECT_EQ(merged, (ProbabilityBound{1.0, 1.0}));
  EXPECT_EQ(calc.ComputeMergedProbability(segments, SegmentSet{3, 4}),
            (ProbabilityBound{1.0, 1.0}));

  // Conjunction with three clamped [1.0, 1.0] clauses and a 0.001 clause must
  // stay bounded at 0.001 rather than overflowing above min_of_maxes.
  ProbabilityBound conj = calc.ComputeConjunctiveProbability(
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
    BigramProbabilityCalculator calc(std::move(frequencies));

    std::vector<Segment> segments = {
        {{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'}},
        {{'a', 'b', 'c', 'd', 'e', 'f'}},
        {{'g', 'h', 'i', 'j', 'k', 'l'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    // B = 12 * 0.2 = 2.40, C = 66 * 0.04 = 2.64 => B - C = -0.24 < 0 and
    // max_pair = 0.36, whereas Dawson-Sankoff gives rho = floor(2C/B) = 2 (k = 3)
    // and 2 * (2.40 - 2.64 / 3) / 4 = 0.76.
    ProbabilityBound b = calc.ComputeProbability(segments, 0);
    EXPECT_NEAR(b.Min(), 0.76, 1e-12);
    EXPECT_DOUBLE_EQ(b.Max(), 1.0);

    ProbabilityBound merged =
        calc.ComputeMergedProbability(segments, SegmentSet{1, 2});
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
    BigramProbabilityCalculator calc(std::move(frequencies));
    std::vector<Segment> segments = {
        {{'a', 'b', 'c'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    ProbabilityBound b = calc.ComputeProbability(segments, 0);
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
    BigramProbabilityCalculator calc(std::move(frequencies));

    std::vector<Segment> segments = {
        {{'a', 'b', 'c'}},
        {{'d'}},
        {{'a', 'b'}},
        {{'c', 'd'}},
        {{'a', 'b', 'c', 'd'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    ProbabilityBound expected = calc.ComputeProbability(segments, 4);
    EXPECT_NEAR(expected.Min(), 0.75, 1e-12);
    EXPECT_NEAR(expected.Max(), 0.75, 1e-12);

    ProbabilityBound merged_01 =
        calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
    EXPECT_NEAR(merged_01.Min(), 0.75, 1e-12);
    EXPECT_NEAR(merged_01.Max(), 0.75, 1e-12);

    ProbabilityBound merged_23 =
        calc.ComputeMergedProbability(segments, SegmentSet{2, 3});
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
    BigramProbabilityCalculator calc(std::move(frequencies));

    std::vector<Segment> segments = {
        {{'a', 'b', 'c'}},
        {{'d'}},
        {{'a', 'b', 'c', 'd'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    ProbabilityBound expected = calc.ComputeProbability(segments, 2);
    EXPECT_DOUBLE_EQ(expected.Min(), 1.0);
    EXPECT_DOUBLE_EQ(expected.Max(), 1.0);

    ProbabilityBound merged =
        calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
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
    BigramProbabilityCalculator calc(std::move(frequencies));

    std::vector<Segment> segments = {
        {{'a', 'b', 'd'}},
        {{'c', 'e', 'f', 'g'}},
        {{'a', 'b', 'c', 'd', 'e', 'f', 'g'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    // Run ComputeMergedProbability({0, 1}) on cold cache first so it executes
    // the cross-segment accumulation order that triggers negative FP residual.
    ProbabilityBound merged =
        calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
    EXPECT_NEAR(merged.Min(), 0.6, 1e-12);
    EXPECT_NEAR(merged.Max(), 0.6, 1e-12);

    ProbabilityBound direct = calc.ComputeProbability(segments, 2);
    EXPECT_NEAR(direct.Min(), 0.6, 1e-12);
    EXPECT_NEAR(direct.Max(), 0.6, 1e-12);
  }
}

TEST(BigramProbabilityCalculatorTest,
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
  BigramProbabilityCalculator calc(std::move(frequencies));

  std::vector<Segment> segments = {
      {{'a', 'b', 'c'}},
      {{'d', 'e'}},
      {{'a', 'b', 'd'}},
      {{'c', 'e'}},
      {{'a', 'b', 'c', 'd', 'e'}},
  };
  calc.ResetSegmentProbabilities(segments.size());

  // {a,b,c} alone has [0.75, 0.90], while adding two redundant elements {d,e}
  // yields [0.65, 0.75].
  ProbabilityBound expected = calc.ComputeProbability(segments, 4);
  EXPECT_NEAR(expected.Min(), 0.65, 1e-12);
  EXPECT_NEAR(expected.Max(), 0.75, 1e-12);

  ProbabilityBound merged_01 =
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
  EXPECT_NEAR(merged_01.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(merged_01.Max(), expected.Max(), 1e-12);

  // Cache hit via a different partition of the same codepoints must match too.
  ProbabilityBound merged_23 =
      calc.ComputeMergedProbability(segments, SegmentSet{2, 3});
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
  BigramProbabilityCalculator calc(std::move(frequencies));

  std::vector<Segment> segments = {
      {{'a', 'b', 'c'}},
      {{'d', 'e'}},
      {{'a', 'b', 'c', 'd', 'e'}},
  };
  calc.ResetSegmentProbabilities(segments.size());

  // {a,b,c} saturates via Dawson-Sankoff (B - C = 1.0), not via max_single or
  // max_pair (13/15), whereas {a,b,c,d,e} is [13/15, 1.0].
  EXPECT_EQ(calc.ComputeProbability(segments, 0), (ProbabilityBound{1.0, 1.0}));

  ProbabilityBound expected = calc.ComputeProbability(segments, 2);
  EXPECT_NEAR(expected.Min(), 13.0 / 15.0, 1e-12);
  EXPECT_NEAR(expected.Max(), 1.0, 1e-12);

  ProbabilityBound merged =
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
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
  BigramProbabilityCalculator calc(std::move(frequencies));

  SubsetDefinition def_ab_liga{'a', 'b'};
  def_ab_liga.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  SubsetDefinition def_bc_c2sc{'b', 'c'};
  def_bc_c2sc.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));
  SubsetDefinition def_abc_tags{'a', 'b', 'c'};
  def_abc_tags.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  def_abc_tags.feature_tags.insert(HB_TAG('c', '2', 's', 'c'));

  std::vector<Segment> segments = {
      {{'a', 'b'}},      // 0 (overlaps 1 on 'b')
      {{'b', 'c'}},      // 1
      {{'a'}},           // 2 (disjoint from 3)
      {{'b', 'c'}},      // 3
      {{'a', 'b', 'c'}}, // 4
      {def_ab_liga},     // 5
      {def_bc_c2sc},     // 6
      {def_abc_tags},    // 7
  };
  calc.ResetSegmentProbabilities(segments.size());

  // Evaluate overlapping segments first on a cold cache so any double-counting
  // would also poison cache_[{'a', 'b', 'c'}].
  ProbabilityBound overlapping =
      calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
  ProbabilityBound expected = calc.ComputeProbability(segments, 4);
  EXPECT_NEAR(overlapping.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(overlapping.Max(), expected.Max(), 1e-12);

  // Cache hit via disjoint partition must match the true union.
  ProbabilityBound disjoint_cached =
      calc.ComputeMergedProbability(segments, SegmentSet{2, 3});
  EXPECT_NEAR(disjoint_cached.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(disjoint_cached.Max(), expected.Max(), 1e-12);

  // Overlapping segments with feature tags must preserve tags too.
  ProbabilityBound overlapping_tagged =
      calc.ComputeMergedProbability(segments, SegmentSet{5, 6});
  ProbabilityBound expected_tagged = calc.ComputeProbability(segments, 7);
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
    BigramProbabilityCalculator calc(std::move(frequencies));
    std::vector<Segment> segments = {
        {{'a', 'b', 'c'}},
        {{'d', 'e'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    EXPECT_NEAR(calc.ComputeProbability(segments, 0).Min(), 0.75, 1e-12);
    EXPECT_NEAR(calc.ComputeMinMergedProbability(segments, 0), 0.65, 1e-12);
    ProbabilityBound merged =
        calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
    EXPECT_NEAR(merged.Min(), 0.65, 1e-12);
    EXPECT_LE(calc.ComputeMinMergedProbability(segments, 0), merged.Min());
    EXPECT_LE(calc.ComputeMinMergedProbability(segments, 0), merged.Value());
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
    BigramProbabilityCalculator calc(std::move(frequencies));
    std::vector<Segment> segments = {
        {{'a', 'b', 'c'}},
        {{'d', 'e'}},
    };
    calc.ResetSegmentProbabilities(segments.size());

    EXPECT_DOUBLE_EQ(calc.ComputeProbability(segments, 0).Min(), 1.0);
    EXPECT_NEAR(calc.ComputeMinMergedProbability(segments, 0), 13.0 / 15.0,
                1e-12);
    ProbabilityBound merged =
        calc.ComputeMergedProbability(segments, SegmentSet{0, 1});
    EXPECT_NEAR(merged.Min(), 13.0 / 15.0, 1e-12);
    EXPECT_LE(calc.ComputeMinMergedProbability(segments, 0), merged.Min());
  }

  // 3) Monotone saturation (empty, max_single >= 1.0, max_pair >= 1.0) and
  //    feature tags.
  {
    UnicodeFrequencies frequencies{
        {{'z', 'z'}, 10000},
        {{'x', 'x'}, 10000},  // single = 1.0
        {{'y', 'y'}, 6000},
        {{'w', 'w'}, 5000},
        {{'y', 'w'}, 1000},   // pair = 0.6 + 0.5 - 0.1 = 1.0
        {{'k', 'k'}, 1},      // 0.0001 (< feature tag probability 0.001)
    };
    BigramProbabilityCalculator calc(std::move(frequencies));

    SubsetDefinition tagged{'k'};
    tagged.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));

    std::vector<Segment> segments = {
        {{}},          // 0: empty
        {{'x'}},       // 1: max_single >= 1.0
        {{'y', 'w'}},  // 2: max_pair >= 1.0
        {tagged},      // 3: feature tag sets lower bound (0.001)
    };
    calc.ResetSegmentProbabilities(segments.size());

    EXPECT_DOUBLE_EQ(calc.ComputeMinMergedProbability(segments, 0), 1.0);
    EXPECT_DOUBLE_EQ(calc.ComputeMinMergedProbability(segments, 1), 1.0);
    EXPECT_DOUBLE_EQ(calc.ComputeMinMergedProbability(segments, 2), 1.0);
    EXPECT_DOUBLE_EQ(calc.ComputeMinMergedProbability(segments, 3), 0.001);
  }
}

}  // namespace ift::freq
