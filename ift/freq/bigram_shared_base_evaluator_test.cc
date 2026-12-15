#include "ift/freq/bigram_shared_base_evaluator.h"

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

#include "absl/types/span.h"
#include "gtest/gtest.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/encoder/segment.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/freq/bigram_probability_calculator.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/segment_probability_cache.h"
#include "ift/freq/unicode_frequencies.h"

using ift::common::SegmentSet;
using ift::encoder::Segment;
using ift::encoder::SegmentList;
using ift::encoder::SubsetDefinition;

namespace ift::freq {

namespace {

using CacheEntry = BigramSharedBaseEvaluator::BigramSegmentCacheEntry;

std::vector<uint32_t> ClauseOrder(absl::Span<const SegmentSet> clauses) {
  std::vector<uint32_t> order(clauses.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
    return clauses[a].size() < clauses[b].size();
  });
  return order;
}

ProbabilityBound ReferenceMerged(const BigramProbabilityCalculator& calc,
                                 const SegmentList& segments,
                                 const SegmentSet& segs) {
  SubsetDefinition union_def;
  for (uint32_t s : segs) {
    union_def.Union(segments.at(s).Definition());
  }
  return calc.ComputeProbability(union_def);
}

ProbabilityBound ReferenceConjunctive(const BigramProbabilityCalculator& calc,
                                      const SegmentList& segments,
                                      absl::Span<const SegmentSet> clauses) {
  std::vector<ProbabilityBound> bounds;
  bounds.reserve(clauses.size());
  for (const SegmentSet& clause : clauses) {
    bounds.push_back(ReferenceMerged(calc, segments, clause));
  }
  return calc.ComputeConjunctiveProbability(bounds);
}

UnicodeFrequencies MakeTestFrequencies() {
  UnicodeFrequenciesBuilder builder;
  builder.Add(1, 1, 10000);
  // High-probability codepoints (10..24) and lower-probability codepoints
  // (25..44) satisfying P(a, b) <= min(P(a), P(b)).
  for (uint32_t cp = 10; cp < 45; ++cp) {
    uint64_t count = (cp < 25) ? (3000 + (cp - 10) * 150) : (200 + cp * 10);
    builder.Add(cp, cp, count);
  }
  for (uint32_t a = 10; a < 45; ++a) {
    for (uint32_t b = a + 1; b < 45; ++b) {
      if ((a * 5 + b * 7) % 3 != 0) {
        uint64_t min_u =
            std::min((a < 25) ? (3000 + (a - 10) * 150) : (200 + a * 10),
                     (b < 25) ? (3000 + (b - 10) * 150) : (200 + b * 10));
        builder.Add(a, b,
                    std::min<uint64_t>(min_u, 50 + ((a * 11 + b * 13) % 900)));
      }
    }
  }
  return std::move(builder).Build();
}

CacheEntry MakeSingleCodepointEntry(const UnicodeFrequencies& freqs,
                                    uint32_t cp) {
  CacheEntry entry;
  UnicodeFrequencies::CodepointId id = freqs.LookupCodepointId(cp);
  double p = freqs.ProbabilityForId(id);
  entry.cps.push_back(cp);
  entry.cp_ids.push_back(id);
  entry.unigram_probs.push_back(p);
  entry.partial_totals.push_back(0.0);
  entry.unigram_total = p;
  entry.max_single_bound = p;
  entry.codepoints_bound = ProbabilityBound(p, p);
  entry.bound = entry.codepoints_bound;
  entry.monotone_min_bound = p;
  return entry;
}

}  // namespace

TEST(BigramSharedBaseEvaluatorTest, ConjunctiveBoundAccumulator) {
  BigramSharedBaseEvaluator::ConjunctiveBoundAccumulator acc;
  EXPECT_FALSE(acc.IsZero());
  EXPECT_FALSE(acc.LowerBoundIsZero());
  EXPECT_DOUBLE_EQ(acc.MinOfMaxes(), 1.0);
  EXPECT_EQ(acc.Result(), ProbabilityBound(1.0, 1.0));

  acc.Add(ProbabilityBound(0.6, 0.9));
  EXPECT_FALSE(acc.IsZero());
  EXPECT_FALSE(acc.LowerBoundIsZero());
  EXPECT_DOUBLE_EQ(acc.MinOfMaxes(), 0.9);
  EXPECT_NEAR(acc.Result().Min(), 0.6, 1e-12);
  EXPECT_DOUBLE_EQ(acc.Result().Max(), 0.9);

  acc.Add(ProbabilityBound(0.5, 0.8));
  EXPECT_FALSE(acc.LowerBoundIsZero());
  EXPECT_DOUBLE_EQ(acc.MinOfMaxes(), 0.8);
  EXPECT_NEAR(acc.Result().Min(), 0.1, 1e-12);

  // Adding a third bound with min 0.7 pushes count - sum_min = 3 - 1.8 = 1.2
  // >= 1.
  acc.Add(ProbabilityBound(0.7, 0.95));
  EXPECT_TRUE(acc.LowerBoundIsZero());
  EXPECT_DOUBLE_EQ(acc.MinOfMaxes(), 0.8);
  EXPECT_DOUBLE_EQ(acc.Result().Min(), 0.0);
  EXPECT_DOUBLE_EQ(acc.Result().Max(), 0.8);

  acc.Add(ProbabilityBound(0.0, 0.0));
  EXPECT_TRUE(acc.IsZero());
  EXPECT_EQ(acc.Result(), ProbabilityBound(0.0, 0.0));
}

TEST(BigramSharedBaseEvaluatorTest, FinalizeKouniasBoundEdgeCases) {
  double max_partial = -1.0;
  EXPECT_EQ(BigramSharedBaseEvaluator::FinalizeKouniasBound(
                0.0, 0.0, 0.0, 0.0, {}, {}, &max_partial),
            ProbabilityBound(0.0, 0.0));
  EXPECT_DOUBLE_EQ(max_partial, 0.0);

  std::vector<double> single_u = {0.42};
  std::vector<double> single_p = {0.0};
  EXPECT_EQ(BigramSharedBaseEvaluator::FinalizeKouniasBound(
                0.42, 0.0, 0.42, 0.0, single_u, single_p, &max_partial),
            ProbabilityBound(0.42, 0.42));
  EXPECT_DOUBLE_EQ(max_partial, 0.0);

  // n = 4 exercises leave-one-out Dawson-Sankoff terms and reports max_partial.
  std::vector<double> u4 = {0.3, 0.25, 0.2, 0.15};
  std::vector<double> p4 = {0.10, 0.12, 0.08, 0.06};
  ProbabilityBound b4 = BigramSharedBaseEvaluator::FinalizeKouniasBound(
      0.9, 0.18, 0.3, 0.49, u4, p4, &max_partial);
  EXPECT_DOUBLE_EQ(max_partial, 0.12);
  EXPECT_NEAR(b4.Max(), 0.9 - 0.12, 1e-12);
  EXPECT_GE(b4.Min(), 0.49);
  EXPECT_LE(b4.Min(), b4.Max());
}

TEST(BigramSharedBaseEvaluatorTest,
     ComputeDisjointMergedBoundMatchesReference) {
  UnicodeFrequencies freqs = MakeTestFrequencies();
  BigramProbabilityCalculator calc(MakeTestFrequencies());

  // Mix of known codepoints (10..21) and unknown kInvalid codepoints (500,
  // 501).
  std::vector<uint32_t> cps = {10, 11, 12, 13, 14,  15,
                               16, 17, 18, 19, 500, 501};
  std::vector<CacheEntry> owned_entries;
  owned_entries.reserve(cps.size());
  std::vector<const CacheEntry*> entry_ptrs;
  entry_ptrs.reserve(cps.size());
  SubsetDefinition union_def;
  double unigram_total = 0.0;
  double max_single = 0.0;
  for (uint32_t cp : cps) {
    union_def.codepoints.insert(cp);
    owned_entries.push_back(MakeSingleCodepointEntry(freqs, cp));
    unigram_total += owned_entries.back().unigram_total;
    max_single = std::max(max_single, owned_entries.back().max_single_bound);
  }
  for (const auto& e : owned_entries) {
    entry_ptrs.push_back(&e);
  }

  ProbabilityBound expected = calc.ComputeProbability(union_def);
  ProbabilityBound actual =
      BigramSharedBaseEvaluator::ComputeDisjointMergedBound(
          freqs, entry_ptrs, cps.size(), unigram_total, /*bigram_total=*/0.0,
          max_single, /*max_pair_bound=*/0.0);
  EXPECT_NEAR(actual.Min(), expected.Min(), 1e-12);
  EXPECT_NEAR(actual.Max(), expected.Max(), 1e-12);
}

TEST(BigramSharedBaseEvaluatorTest, TryComputeConjunctivePreconditionGuards) {
  BigramProbabilityCalculator calc(MakeTestFrequencies());
  std::vector<Segment> seg_vec;
  for (uint32_t i = 0; i < 16; ++i) {
    seg_vec.push_back(Segment{{10 + i}});
  }
  // Segment 16 overlaps segment 0 (shares cp 10).
  seg_vec.push_back(Segment{{10, 999}});
  auto segments = SegmentList::Create(std::move(seg_vec));
  auto cache = *SegmentProbabilityCache<CacheEntry>::Create(segments);
  BigramSharedBaseEvaluator evaluator(calc, cache);

  auto unused_fallback = [&](const SegmentSet& c) {
    return ReferenceMerged(calc, *segments, c);
  };

  // Fewer than 4 clauses -> nullopt.
  std::vector<SegmentSet> too_few = {
      {0, 1, 2, 3, 4}, {0, 1, 2, 3, 5}, {0, 1, 2, 3, 4, 5}};
  EXPECT_EQ(evaluator.TryComputeConjunctive(too_few, ClauseOrder(too_few),
                                            unused_fallback),
            std::nullopt);

  // Shared base smaller than 4 segments -> nullopt.
  std::vector<SegmentSet> small_base = {
      {0, 1, 2, 4}, {0, 1, 2, 5}, {0, 1, 2, 4, 5}, {0, 1, 2, 6}};
  EXPECT_EQ(evaluator.TryComputeConjunctive(small_base, ClauseOrder(small_base),
                                            unused_fallback),
            std::nullopt);

  // Identical clauses (union_extra.empty()) -> nullopt.
  std::vector<SegmentSet> identical(5, SegmentSet{0, 1, 2, 3, 4});
  EXPECT_EQ(evaluator.TryComputeConjunctive(identical, ClauseOrder(identical),
                                            unused_fallback),
            std::nullopt);

  // Disjoint single-use extra segments (no reuse across clauses) -> nullopt.
  std::vector<SegmentSet> no_reuse;
  for (uint32_t s = 5; s < 10; ++s) {
    no_reuse.push_back({0, 1, 2, 3, 4, s});
  }
  EXPECT_EQ(evaluator.TryComputeConjunctive(no_reuse, ClauseOrder(no_reuse),
                                            unused_fallback),
            std::nullopt);

  // Overlapping codepoint in shared base -> nullopt.
  std::vector<SegmentSet> overlapping_base = {{0, 1, 2, 16, 4},
                                              {0, 1, 2, 16, 5},
                                              {0, 1, 2, 16, 4, 5},
                                              {0, 1, 2, 16, 6},
                                              {0, 1, 2, 16, 5, 6}};
  EXPECT_EQ(
      evaluator.TryComputeConjunctive(
          overlapping_base, ClauseOrder(overlapping_base), unused_fallback),
      std::nullopt);

  // Noisy synthetic frequencies where P(a, b) > min(P(a), P(b)) -> nullopt.
  UnicodeFrequencies noisy_freqs{
      {{'z', 'z'}, 100}, {{'a', 'a'}, 15}, {{'b', 'b'}, 15}, {{'c', 'c'}, 15},
      {{'d', 'd'}, 15},  {{'e', 'e'}, 20}, {{'f', 'f'}, 20}, {{'a', 'e'}, 50},
  };
  ASSERT_FALSE(noisy_freqs.PairsBoundedByUnigrams());
  BigramProbabilityCalculator noisy_calc(std::move(noisy_freqs));
  auto noisy_segments = SegmentList::Create({
      Segment{{'a'}},
      Segment{{'b'}},
      Segment{{'c'}},
      Segment{{'d'}},
      Segment{{'e'}},
      Segment{{'f'}},
  });
  auto noisy_cache =
      *SegmentProbabilityCache<CacheEntry>::Create(noisy_segments);
  BigramSharedBaseEvaluator noisy_eval(noisy_calc, noisy_cache);
  std::vector<SegmentSet> noisy_clauses = {
      {0, 1, 2, 3, 4}, {0, 1, 2, 3, 5}, {0, 1, 2, 3, 4, 5}, {0, 1, 2, 3, 4}};
  EXPECT_EQ(noisy_eval.TryComputeConjunctive(
                noisy_clauses, ClauseOrder(noisy_clauses),
                [&](const SegmentSet& c) {
                  return ReferenceMerged(noisy_calc, *noisy_segments, c);
                }),
            std::nullopt);
}

TEST(BigramSharedBaseEvaluatorTest,
     TryComputeConjunctive_SiblingCandidatesFastPathAndFallback) {
  BigramProbabilityCalculator calc(MakeTestFrequencies());

  std::vector<Segment> seg_vec;
  for (uint32_t i = 0; i < 30; ++i) {
    seg_vec.push_back(Segment{{10 + i}});
  }
  // Segment 30: unknown codepoint (kInvalid).
  seg_vec.push_back(Segment{{999}});
  // Segment 31: feature tag + codepoint.
  SubsetDefinition tagged{40};
  tagged.feature_tags.insert(HB_TAG('d', 'l', 'i', 'g'));
  seg_vec.push_back(Segment{tagged});
  // Segment 32: overlaps segment 0 (shares cp 10).
  seg_vec.push_back(Segment{{10, 41}});
  // Segment 33: saturated (P(1) == 1.0).
  seg_vec.push_back(Segment{{1}});

  auto segments = SegmentList::Create(std::move(seg_vec));
  auto cache = *SegmentProbabilityCache<CacheEntry>::Create(segments);
  BigramSharedBaseEvaluator evaluator(calc, cache);

  // High-probability base D = {0..9} with 3 x 4 = 12 clauses across sibling
  // candidates D U {cand_k}, exercising common-prefix discovery, cross-summary
  // anchoring/diff-extension, unknown codepoints, and feature tags.
  SegmentSet base_d{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  std::vector<uint32_t> group_a = {15, 16, 17};
  std::vector<uint32_t> group_b = {18, 19, 30, 31};

  for (uint32_t cand : {10u, 11u, 12u, 13u, 14u, 15u}) {
    std::vector<SegmentSet> clauses;
    for (uint32_t a : group_a) {
      for (uint32_t b : group_b) {
        SegmentSet c = base_d;
        c.insert(cand);
        c.insert(a);
        c.insert(b);
        clauses.push_back(std::move(c));
      }
    }
    // Also include one clause equal to shared_base (extra.empty()) on cand=12.
    if (cand == 12u) {
      SegmentSet c = base_d;
      c.insert(cand);
      clauses.push_back(std::move(c));
    }

    size_t fallback_calls = 0;
    auto actual = evaluator.TryComputeConjunctive(
        clauses, ClauseOrder(clauses), [&](const SegmentSet& c) {
          ++fallback_calls;
          return ReferenceMerged(calc, *segments, c);
        });
    ASSERT_TRUE(actual.has_value()) << "cand=" << cand;
    ProbabilityBound expected = ReferenceConjunctive(calc, *segments, clauses);
    EXPECT_NEAR(actual->Min(), expected.Min(), 1e-12) << "cand=" << cand;
    EXPECT_NEAR(actual->Max(), expected.Max(), 1e-12) << "cand=" << cand;
    EXPECT_EQ(fallback_calls, 0u) << "cand=" << cand;
  }

  // Saturated base (includes segment 33 with P(1) == 1.0) returns (1.0, 1.0).
  std::vector<SegmentSet> sat_clauses;
  for (uint32_t a : group_a) {
    for (uint32_t b : {18u, 19u}) {
      SegmentSet c = base_d;
      c.insert(33);
      c.insert(a);
      c.insert(b);
      sat_clauses.push_back(std::move(c));
    }
  }
  auto sat_res = evaluator.TryComputeConjunctive(
      sat_clauses, ClauseOrder(sat_clauses),
      [&](const SegmentSet& c) { return ReferenceMerged(calc, *segments, c); });
  ASSERT_TRUE(sat_res.has_value());
  EXPECT_EQ(*sat_res, ProbabilityBound(1.0, 1.0));

  // Low-probability 8-segment base where unigram_total < 1.0 exercises the
  // fallback_merged path for clauses whose Kounias bound depends on
  // per-codepoint partials.
  SegmentSet low_base{17, 18, 19, 20, 21, 22, 23, 24};
  std::vector<SegmentSet> low_clauses;
  for (uint32_t a : {25u, 26u, 27u, 28u}) {
    for (uint32_t b : {29u, 30u, 31u}) {
      SegmentSet c = low_base;
      c.insert(a);
      c.insert(b);
      low_clauses.push_back(std::move(c));
    }
    SegmentSet c_single = low_base;
    c_single.insert(a);
    low_clauses.push_back(std::move(c_single));
  }
  size_t low_fallbacks = 0;
  auto actual_low = evaluator.TryComputeConjunctive(
      low_clauses, ClauseOrder(low_clauses), [&](const SegmentSet& c) {
        ++low_fallbacks;
        return ReferenceMerged(calc, *segments, c);
      });
  ASSERT_TRUE(actual_low.has_value());
  EXPECT_GT(low_fallbacks, 0u);
  ProbabilityBound expected_low =
      ReferenceConjunctive(calc, *segments, low_clauses);
  EXPECT_NEAR(actual_low->Min(), expected_low.Min(), 1e-12);
  EXPECT_NEAR(actual_low->Max(), expected_low.Max(), 1e-12);
}

TEST(BigramSharedBaseEvaluatorTest,
     TryComputeMergedFromCache_HitExtensionAndEpochInvalidation) {
  BigramProbabilityCalculator calc(MakeTestFrequencies());

  std::vector<Segment> seg_vec;
  for (uint32_t i = 0; i < 20; ++i) {
    seg_vec.push_back(Segment{{10 + i}});
  }
  // Segments 20..21: unknown codepoints (kInvalid).
  seg_vec.push_back(Segment{{500}});
  seg_vec.push_back(Segment{{501}});
  // Segment 22: feature tag.
  SubsetDefinition tagged{35};
  tagged.feature_tags.insert(HB_TAG('l', 'i', 'g', 'a'));
  seg_vec.push_back(Segment{tagged});
  // Segment 23: overlaps segment 0 (shares cp 10).
  seg_vec.push_back(Segment{{10, 502}});

  auto segments = SegmentList::Create(std::move(seg_vec));
  auto cache = *SegmentProbabilityCache<CacheEntry>::Create(segments);
  BigramSharedBaseEvaluator evaluator(calc, cache);

  SegmentSet base{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  // Before any conjunctive query populates the clause cache, returns nullopt.
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(base), std::nullopt);
  // Queries smaller than kMinSegmentsForClauseStateCache always return nullopt.
  EXPECT_EQ(evaluator.TryComputeMergedFromCache({0, 1, 2, 3}), std::nullopt);

  // Populate cached_clause_states_ with `base` via a shared-base query.
  std::vector<SegmentSet> seed_clauses;
  for (uint32_t a : {10u, 11u}) {
    for (uint32_t b : {12u, 13u}) {
      SegmentSet c = base;
      c.insert(a);
      c.insert(b);
      seed_clauses.push_back(std::move(c));
    }
  }
  ASSERT_TRUE(
      evaluator
          .TryComputeConjunctive(seed_clauses, ClauseOrder(seed_clauses),
                                 [&](const SegmentSet& c) {
                                   return ReferenceMerged(calc, *segments, c);
                                 })
          .has_value());

  // Exact hit on `base`.
  auto cached_base = evaluator.TryComputeMergedFromCache(base);
  ASSERT_TRUE(cached_base.has_value());
  ProbabilityBound expected_base = ReferenceMerged(calc, *segments, base);
  EXPECT_NEAR(cached_base->Min(), expected_base.Min(), 1e-12);
  EXPECT_NEAR(cached_base->Max(), expected_base.Max(), 1e-12);

  // Read-only subset extension across >16 supersets (including unknown cps and
  // feature tags) matches reference and never evicts `base`.
  for (uint32_t s = 10; s <= 22; ++s) {
    SegmentSet ext = base;
    ext.insert(s);
    if (s >= 15) {
      ext.insert(s - 5);
    }
    auto actual = evaluator.TryComputeMergedFromCache(ext);
    ASSERT_TRUE(actual.has_value()) << "s=" << s;
    ProbabilityBound expected = ReferenceMerged(calc, *segments, ext);
    EXPECT_NEAR(actual->Min(), expected.Min(), 1e-12) << "s=" << s;
    EXPECT_NEAR(actual->Max(), expected.Max(), 1e-12) << "s=" << s;
  }
  EXPECT_TRUE(evaluator.TryComputeMergedFromCache(base).has_value());

  // Overlapping extra segment (23 shares cp 10 with segment 0) falls back to
  // deduplicated union and matches reference.
  SegmentSet overlapping = base;
  overlapping.insert(23);
  auto actual_ov = evaluator.TryComputeMergedFromCache(overlapping);
  ASSERT_TRUE(actual_ov.has_value());
  ProbabilityBound expected_ov = ReferenceMerged(calc, *segments, overlapping);
  EXPECT_NEAR(actual_ov->Min(), expected_ov.Min(), 1e-12);
  EXPECT_NEAR(actual_ov->Max(), expected_ov.Max(), 1e-12);

  // Mutating a segment bumps SegmentList epoch and invalidates cached states.
  segments->Set(0, Segment{{1}});  // P(1) == 1.0 (saturated)
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(base), std::nullopt);
  auto res_after = evaluator.TryComputeConjunctive(
      seed_clauses, ClauseOrder(seed_clauses),
      [&](const SegmentSet& c) { return ReferenceMerged(calc, *segments, c); });
  ASSERT_TRUE(res_after.has_value());
  EXPECT_EQ(*res_after, ProbabilityBound(1.0, 1.0));
}

TEST(BigramSharedBaseEvaluatorTest,
     ComputeDisjointMergedWithPrefixCache_CommonPrefixDiscovery) {
  UnicodeFrequencies freqs = MakeTestFrequencies();
  BigramProbabilityCalculator calc(MakeTestFrequencies());

  std::vector<Segment> seg_vec;
  for (uint32_t i = 0; i < 30; ++i) {
    seg_vec.push_back(Segment{{10 + i}});
  }
  auto segments = SegmentList::Create(std::move(seg_vec));
  auto cache = *SegmentProbabilityCache<CacheEntry>::Create(segments);
  BigramSharedBaseEvaluator evaluator(calc, cache);

  auto eval_via_prefix_cache = [&](const SegmentSet& query) {
    if (auto hit = evaluator.TryComputeMergedFromCache(query);
        hit.has_value()) {
      return *hit;
    }
    std::vector<CacheEntry> owned;
    owned.reserve(query.size());
    std::vector<const CacheEntry*> ptrs;
    ptrs.reserve(query.size());
    double unigram_total = 0.0;
    double max_single = 0.0;
    for (uint32_t s : query) {
      owned.push_back(MakeSingleCodepointEntry(freqs, 10 + s));
      unigram_total += owned.back().unigram_total;
      max_single = std::max(max_single, owned.back().max_single_bound);
    }
    for (const auto& e : owned) {
      ptrs.push_back(&e);
    }
    return evaluator.ComputeDisjointMergedWithPrefixCache(
        query, ptrs, query.size(), unigram_total, /*bigram_total=*/0.0,
        max_single, /*max_pair_bound=*/0.0);
  };

  // Two large queries with small intersection (< 8) do not populate the cache.
  SegmentSet disjoint_a{0, 1, 2, 3, 4, 5, 6, 7};
  SegmentSet disjoint_b{8, 9, 10, 11, 12, 13, 14, 15};
  eval_via_prefix_cache(disjoint_a);
  eval_via_prefix_cache(disjoint_b);
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(disjoint_a), std::nullopt);
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(disjoint_b), std::nullopt);

  // Interleaved 2-clause candidate sweep: (base1 U {c_k}) and (base2 U {c_k})
  // miss on the first candidate, discover and cache each shared prefix on the
  // second candidate, and then hit TryComputeMergedFromCache on subsequent
  // candidates.
  SegmentSet base1{2, 3, 4, 5, 6, 7, 8, 9, 10};
  SegmentSet base2{12, 13, 14, 15, 16, 17, 18, 19, 20};

  SegmentSet b1_c1 = base1;
  b1_c1.insert(21);
  SegmentSet b2_c1 = base2;
  b2_c1.insert(21);
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(b1_c1), std::nullopt);
  eval_via_prefix_cache(b1_c1);
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(b2_c1), std::nullopt);
  eval_via_prefix_cache(b2_c1);

  // Second candidate discovers and caches base1 and base2.
  for (const SegmentSet& base : {base1, base2}) {
    SegmentSet query = base;
    query.insert(22);
    EXPECT_EQ(evaluator.TryComputeMergedFromCache(query), std::nullopt);
    ProbabilityBound actual = eval_via_prefix_cache(query);
    ProbabilityBound expected = ReferenceMerged(calc, *segments, query);
    EXPECT_NEAR(actual.Min(), expected.Min(), 1e-12);
    EXPECT_NEAR(actual.Max(), expected.Max(), 1e-12);
  }

  // Subsequent candidates and exact base queries hit TryComputeMergedFromCache.
  for (uint32_t cand : {23u, 24u, 25u}) {
    for (const SegmentSet& base : {base1, base2}) {
      SegmentSet query = base;
      query.insert(cand);
      auto actual = evaluator.TryComputeMergedFromCache(query);
      ASSERT_TRUE(actual.has_value()) << "cand=" << cand;
      ProbabilityBound expected = ReferenceMerged(calc, *segments, query);
      EXPECT_NEAR(actual->Min(), expected.Min(), 1e-12) << "cand=" << cand;
      EXPECT_NEAR(actual->Max(), expected.Max(), 1e-12) << "cand=" << cand;
    }
  }
  for (const SegmentSet& base : {base1, base2}) {
    auto actual = evaluator.TryComputeMergedFromCache(base);
    ASSERT_TRUE(actual.has_value());
    ProbabilityBound expected = ReferenceMerged(calc, *segments, base);
    EXPECT_NEAR(actual->Min(), expected.Min(), 1e-12);
    EXPECT_NEAR(actual->Max(), expected.Max(), 1e-12);
  }

  // Epoch bump clears both cached states and recent merged query history.
  segments->Set(0, Segment{{10}});
  EXPECT_EQ(evaluator.TryComputeMergedFromCache(base1), std::nullopt);
}

}  // namespace ift::freq
