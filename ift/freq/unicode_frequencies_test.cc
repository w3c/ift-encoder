#include "ift/freq/unicode_frequencies.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "absl/types/span.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ift/common/int_set.h"

using ift::common::CodepointSet;
using testing::DoubleEq;
using testing::Not;

namespace ift::freq {

TEST(UnicodeFrequenciesTest, ProbabilityFor_NoFrequencies) {
  UnicodeFrequencies freq;
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 2), 0.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1), 0.0);
}

TEST(UnicodeFrequenciesTest, ProbabilityFor) {
  UnicodeFrequencies freq{
      {{1, 2}, 10},
      {{3, 2}, 20},
      {{1, 1}, 5},
  };

  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 2), 10.0 / 20.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(2, 1), 10.0 / 20.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(2, 3), 20.0 / 20.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(3, 2), 20.0 / 20.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1), 5.0 / 20.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 1), 5.0 / 20.0);
}

TEST(UnicodeFrequenciesTest, ProbabilityFor_MissingFrequency) {
  UnicodeFrequencies freq{
      {{1, 2}, 10},
      {{2, 3}, 20},
      {{3, 3}, 15},
  };

  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1), 1.0 / 20.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 1), 1.0 / 20.0);

  // For P(a n b) with unknown probabilities they are assumed to be
  // independent.
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(4, 5), 1.0 / (20.0 * 20.0));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(3, 4), 15.0 / (20.0 * 20.0));
}

TEST(UnicodeFrequenciesTest, AddAccumulates) {
  UnicodeFrequenciesBuilder builder;

  builder.Add(2, 3, 20);
  EXPECT_DOUBLE_EQ(builder.Build().ProbabilityFor(2, 3), 20.0 / 20.0);

  builder.Add(1, 2, 10);
  EXPECT_DOUBLE_EQ(builder.Build().ProbabilityFor(1, 2), 10.0 / 20.0);

  builder.Add(2, 1, 15);
  EXPECT_DOUBLE_EQ(builder.Build().ProbabilityFor(1, 2), 1.0);
  EXPECT_DOUBLE_EQ(builder.Build().ProbabilityFor(2, 3), 20.0 / 25.0);
}

TEST(UnicodeFrequenciesTest, CoveredCodepoints) {
  UnicodeFrequencies freq{
      {{1, 2}, 10},
      {{1, 1}, 5},
      {{3, 2}, 20},
      {{5, 5}, 10},
  };
  EXPECT_EQ(freq.CoveredCodepoints(), (CodepointSet{1, 5}));

  UnicodeFrequencies empty;
  EXPECT_EQ(empty.CoveredCodepoints(), (CodepointSet{}));
}

TEST(UnicodeFrequenciesTest, FilteredBuilder) {
  CodepointSet filter{1, 2};
  UnicodeFrequenciesBuilder builder(filter);
  UnicodeFrequenciesBuilder unfiltered_builder;

  builder.Add(1, 2, 10);  // Kept
  unfiltered_builder.Add(1, 2, 10);

  builder.Add(2, 3, 20);  // Ignored (3 not in filter)
  unfiltered_builder.Add(2, 3, 20);

  builder.Add(1, 1, 5);  // Kept
  unfiltered_builder.Add(1, 1, 5);

  UnicodeFrequencies freq = builder.Build();
  UnicodeFrequencies unfiltered_freq = unfiltered_builder.Build();

  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 2),
                   unfiltered_freq.ProbabilityFor(1, 2));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1), unfiltered_freq.ProbabilityFor(1));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(2), unfiltered_freq.ProbabilityFor(2));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(3), unfiltered_freq.ProbabilityFor(3));

  // (2, 3) is filtered out and should equal the default probability
  EXPECT_THAT(freq.ProbabilityFor(2, 3),
              Not(DoubleEq(unfiltered_freq.ProbabilityFor(2, 3))));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(2, 3),
                   unfiltered_freq.ProbabilityFor(100, 200));
}

TEST(UnicodeFrequenciesTest, LookupCodepointIdAndProbabilityForIds) {
  UnicodeFrequencies freq{
      {{10, 10}, 5},
      {{20, 20}, 10},
      {{10, 20}, 4},
      {{30, 40}, 8},  // Bigram-only endpoints (no unigrams).
  };

  using CodepointId = UnicodeFrequencies::CodepointId;
  CodepointId id10 = freq.LookupCodepointId(10);
  CodepointId id20 = freq.LookupCodepointId(20);
  CodepointId id30 = freq.LookupCodepointId(30);
  CodepointId id40 = freq.LookupCodepointId(40);
  CodepointId id_missing = freq.LookupCodepointId(99);

  EXPECT_NE(id10, CodepointId::kInvalid);
  EXPECT_NE(id20, CodepointId::kInvalid);
  EXPECT_NE(id30, CodepointId::kInvalid);
  EXPECT_NE(id40, CodepointId::kInvalid);
  EXPECT_EQ(id_missing, CodepointId::kInvalid);

  EXPECT_DOUBLE_EQ(freq.ProbabilityForId(id10), 5.0 / 10.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityForId(id30), 1.0 / 10.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityForId(id_missing), 1.0 / 10.0);

  double p10 = freq.ProbabilityForId(id10);
  double p20 = freq.ProbabilityForId(id20);
  double p_unknown = freq.ProbabilityForId(id_missing);

  EXPECT_DOUBLE_EQ(freq.ProbabilityForIds(id10, id20, p10, p20), 4.0 / 10.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityForIds(id20, id10, p20, p10), 4.0 / 10.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityForIds(id10, id10, p10, p10), p10);
  // Two unknown codepoints must NOT collide as equal in ProbabilityForIds.
  EXPECT_DOUBLE_EQ(
      freq.ProbabilityForIds(id_missing, id_missing, p_unknown, p_unknown),
      p_unknown * p_unknown);
  // Whereas ProbabilityFor(cp, cp, p, p) returns p even for an unknown cp.
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(99, 99, p_unknown, p_unknown),
                   p_unknown);
}

TEST(UnicodeFrequenciesTest, OutOfBoundsCodepointIdThrows) {
  using CodepointId = UnicodeFrequencies::CodepointId;
  UnicodeFrequencies freq{
      {{10, 10}, 5},
      {{20, 20}, 10},
      {{10, 20}, 4},
  };
  CodepointId id10 = freq.LookupCodepointId(10);
  CodepointId bogus_id = static_cast<CodepointId>(999);

  EXPECT_THROW(freq.ProbabilityForId(bogus_id), std::out_of_range);
  EXPECT_THROW(freq.ProbabilityForIds(id10, bogus_id, 0.5, 0.1),
               std::out_of_range);
  EXPECT_THROW(freq.ProbabilityForIds(bogus_id, id10, 0.1, 0.5),
               std::out_of_range);
  EXPECT_THROW(freq.ProbabilityForIds(bogus_id, bogus_id, 0.1, 0.1),
               std::out_of_range);

  // Also fail fast on unigram-only datasets where row_offsets_ is empty.
  UnicodeFrequencies unigrams_only{
      {{10, 10}, 5},
      {{20, 20}, 10},
  };
  CodepointId uni_id10 = unigrams_only.LookupCodepointId(10);
  EXPECT_THROW(unigrams_only.ProbabilityForId(bogus_id), std::out_of_range);
  EXPECT_THROW(unigrams_only.ProbabilityForIds(uni_id10, bogus_id, 0.5, 0.1),
               std::out_of_range);
  EXPECT_THROW(unigrams_only.ProbabilityForIds(bogus_id, bogus_id, 0.1, 0.1),
               std::out_of_range);
}

TEST(UnicodeFrequenciesTest, FilteredOutAllEntries) {
  UnicodeFrequenciesBuilder builder(CodepointSet{1, 2});
  builder.Add(99, 99, 50);
  builder.Add(100, 101, 100);

  UnicodeFrequencies freq = std::move(builder).Build();
  EXPECT_TRUE(freq.HasData());
  EXPECT_EQ(freq.CoveredCodepoints(), (CodepointSet{}));
  EXPECT_EQ(freq.LookupCodepointId(1),
            UnicodeFrequencies::CodepointId::kInvalid);
  EXPECT_EQ(freq.LookupCodepointId(99),
            UnicodeFrequencies::CodepointId::kInvalid);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1), 1.0 / 100.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 2), (1.0 / 100.0) * (1.0 / 100.0));
  EXPECT_THROW(
      freq.ProbabilityForId(static_cast<UnicodeFrequencies::CodepointId>(0)),
      std::out_of_range);
}

TEST(UnicodeFrequenciesTest, DirectWideCounts) {
  constexpr uint64_t kLargeCount = 3000000000ULL;  // Fits in uint32_t.
  constexpr uint64_t kWideCount = 5000000000ULL;   // Exceeds uint32_t.

  UnicodeFrequenciesBuilder builder;
  builder.Add(1, 1, kLargeCount);
  builder.Add(2, 2, kLargeCount);
  builder.Add(1, 2, kLargeCount);
  builder.Add(2, 1, kLargeCount);  // Merged sum = 6,000,000,000 > UINT32_MAX.
  builder.Add(3, 4, kWideCount);   // Directly > UINT32_MAX (uses counts64_).

  UnicodeFrequencies freq = std::move(builder).Build();
  const double expected_max = static_cast<double>(kLargeCount * 2);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 2), 1.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(3, 4),
                   static_cast<double>(kWideCount) / expected_max);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1),
                   static_cast<double>(kLargeCount) / expected_max);
}

TEST(UnicodeFrequenciesTest, DuplicateBigramPromotionToWideCounts) {
  constexpr uint64_t kLargeCount = 3000000000ULL;  // Fits in uint32_t.

  // All individual counts fit in uint32_t so Build() starts on counts32_ and
  // promotes to counts64_ when the duplicate pair sum overflows UINT32_MAX.
  UnicodeFrequenciesBuilder builder;
  builder.Add(1, 1, kLargeCount);
  builder.Add(2, 2, kLargeCount);
  builder.Add(1, 2, kLargeCount);
  builder.Add(2, 1, kLargeCount);  // Merged sum = 6,000,000,000 > UINT32_MAX.
  builder.Add(3, 4, 12345);

  UnicodeFrequencies freq = std::move(builder).Build();
  const double expected_max = static_cast<double>(kLargeCount * 2);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, 2), 1.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(3, 4), 12345.0 / expected_max);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1),
                   static_cast<double>(kLargeCount) / expected_max);
}

TEST(UnicodeFrequenciesTest, WideCodepointIdsFallback) {
  // Exceed UINT16_MAX distinct codepoints to exercise the 32-bit CSR col path.
  UnicodeFrequenciesBuilder builder;
  constexpr uint32_t kNumCodepoints = 66000;
  for (uint32_t cp = 1; cp <= kNumCodepoints; ++cp) {
    builder.Add(cp, cp, cp);
  }
  builder.Add(1, kNumCodepoints, 12345);
  builder.Add(kNumCodepoints - 1, kNumCodepoints, 54321);

  UnicodeFrequencies freq = std::move(builder).Build();
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, kNumCodepoints),
                   12345.0 / static_cast<double>(kNumCodepoints));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(kNumCodepoints - 1, kNumCodepoints),
                   54321.0 / static_cast<double>(kNumCodepoints));
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1),
                   1.0 / static_cast<double>(kNumCodepoints));
  EXPECT_EQ(freq.CoveredCodepoints().size(), kNumCodepoints);
}

TEST(UnicodeFrequenciesTest, WideCodepointIdsAndWideCountsFallback) {
  // Exercise col_ids32_ + counts64_ both via direct wide count and via
  // duplicate-triggered promotion.
  constexpr uint32_t kNumCodepoints = 66000;
  constexpr uint64_t kLargeCount = 3000000000ULL;
  constexpr uint64_t kWideCount = 5000000000ULL;

  // Path 1: col_ids32_ with direct uint64_t count.
  {
    UnicodeFrequenciesBuilder builder;
    for (uint32_t cp = 1; cp <= kNumCodepoints; ++cp) {
      builder.Add(cp, cp, cp);
    }
    builder.Add(1, kNumCodepoints, kWideCount);
    builder.Add(kNumCodepoints - 1, kNumCodepoints, 54321);

    UnicodeFrequencies freq = std::move(builder).Build();
    const double expected_max = static_cast<double>(kWideCount);
    EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, kNumCodepoints), 1.0);
    EXPECT_DOUBLE_EQ(freq.ProbabilityFor(kNumCodepoints - 1, kNumCodepoints),
                     54321.0 / expected_max);
  }

  // Path 2: col_ids32_ starting on counts32_ and promoting to counts64_.
  {
    UnicodeFrequenciesBuilder builder;
    for (uint32_t cp = 1; cp <= kNumCodepoints; ++cp) {
      builder.Add(cp, cp, cp);
    }
    builder.Add(1, kNumCodepoints, kLargeCount);
    builder.Add(kNumCodepoints, 1, kLargeCount + 1);
    builder.Add(kNumCodepoints - 1, kNumCodepoints, 54321);

    UnicodeFrequencies freq = std::move(builder).Build();
    const double expected_max = static_cast<double>(kLargeCount * 2 + 1);
    EXPECT_DOUBLE_EQ(freq.ProbabilityFor(1, kNumCodepoints), 1.0);
    EXPECT_DOUBLE_EQ(freq.ProbabilityFor(kNumCodepoints - 1, kNumCodepoints),
                     54321.0 / expected_max);
  }
}

TEST(UnicodeFrequenciesTest, MidTablePromotionResumeAndFilteredUnigrams) {
  constexpr uint64_t kHalfPlus = 3000000000ULL;  // Fits in uint32_t.

  UnicodeFrequenciesBuilder builder(CodepointSet{10, 20, 30, 40, 50, 60});
  // Filtered-out duplicate unigram exceeds UINT32_MAX when summed and sets
  // max_count_, while remaining absent from CoveredCodepoints().
  builder.Add(99, 99, kHalfPlus);
  builder.Add(99, 99, kHalfPlus);

  // Kept unigrams assign initial dense ids 0 (10), 1 (20), 2 (30).
  builder.Add(10, 10, 100);
  builder.Add(20, 20, 200);
  builder.Add(30, 30, 300);

  // Row 0 (cp 10): duplicate pair whose merged sum fits in uint32_t, shifting
  // compacted_pos < row_begin before row 1 promotes to uint64_t.
  builder.Add(10, 40, 1000);
  builder.Add(40, 10, 2000);
  builder.Add(10, 50, 5000);

  // Row 1 (cp 20): duplicate pair whose merged sum overflows uint32_t after
  // row 0 was already compacted, plus a non-overflowing pair on the same row.
  builder.Add(20, 40, kHalfPlus);
  builder.Add(40, 20, kHalfPlus + 100);
  builder.Add(20, 50, 7000);

  // Row 2 (cp 30): follows promoted row 1 with both duplicate and unique pairs.
  builder.Add(30, 50, 3000);
  builder.Add(50, 30, 4000);
  builder.Add(30, 60, 8000);

  UnicodeFrequencies freq = std::move(builder).Build();
  const double max_count = static_cast<double>(kHalfPlus * 2 + 100);

  EXPECT_EQ(freq.CoveredCodepoints(), (CodepointSet{10, 20, 30}));
  EXPECT_EQ(freq.LookupCodepointId(99),
            UnicodeFrequencies::CodepointId::kInvalid);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(99), 1.0 / max_count);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(10), 100.0 / max_count);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(10, 40), 3000.0 / max_count);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(10, 50), 5000.0 / max_count);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(20, 40), 1.0);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(20, 50), 7000.0 / max_count);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(30, 50), 7000.0 / max_count);
  EXPECT_DOUBLE_EQ(freq.ProbabilityFor(30, 60), 8000.0 / max_count);
}

TEST(UnicodeFrequenciesTest, ForEachSortedRowPair_MatchesProbabilityForIds) {
  struct TestTarget {
    uint32_t raw_id;
    double unigram_prob;
  };

  auto verify_all_rows = [](const UnicodeFrequencies& freq,
                            const std::vector<uint32_t>& cps) {
    std::vector<TestTarget> all_targets;
    for (uint32_t cp : cps) {
      auto id = freq.LookupCodepointId(cp);
      ASSERT_NE(id, UnicodeFrequencies::CodepointId::kInvalid);
      all_targets.push_back(
          {static_cast<uint32_t>(id), freq.ProbabilityForId(id)});
    }
    std::sort(all_targets.begin(), all_targets.end(),
              [](const TestTarget& a, const TestTarget& b) {
                return a.raw_id < b.raw_id;
              });

    for (size_t i = 0; i < all_targets.size(); ++i) {
      auto targets = absl::MakeConstSpan(all_targets).subspan(i + 1);
      auto row_id =
          static_cast<UnicodeFrequencies::CodepointId>(all_targets[i].raw_id);
      double p_i = all_targets[i].unigram_prob;
      size_t visited = 0;
      bool completed = freq.ForEachSortedRowPair(
          all_targets[i].raw_id, p_i, targets,
          [](size_t k) { return (k % 3) == 1; },
          [&](size_t k, double p_ij) {
            auto col_id =
                static_cast<UnicodeFrequencies::CodepointId>(targets[k].raw_id);
            double expected = freq.ProbabilityForIds(row_id, col_id, p_i,
                                                     targets[k].unigram_prob);
            EXPECT_DOUBLE_EQ(p_ij, expected);
            ++visited;
            return true;
          });
      EXPECT_TRUE(completed);
      size_t expected_visits = 0;
      for (size_t k = 0; k < targets.size(); ++k) {
        if ((k % 3) != 1) ++expected_visits;
      }
      EXPECT_EQ(visited, expected_visits);
    }
  };

  // 1) Dense + sparse CSR rows exercising galloping search across > 32 cols.
  {
    UnicodeFrequenciesBuilder builder;
    std::vector<uint32_t> cps;
    for (uint32_t cp = 1; cp <= 80; ++cp) {
      builder.Add(cp, cp, 100 + cp * 10);
      cps.push_back(cp);
    }
    for (uint32_t a = 1; a <= 80; ++a) {
      for (uint32_t b = a + 1; b <= 80; ++b) {
        if ((a * 7 + b * 13) % 3 == 0) {
          builder.Add(a, b, 5 + (a + b) % 50);
        }
      }
    }
    UnicodeFrequencies freq = std::move(builder).Build();
    verify_all_rows(freq, cps);

    // Early stop when callback returns false.
    auto id1 = freq.LookupCodepointId(1);
    std::vector<TestTarget> targets;
    for (uint32_t cp = 2; cp <= 20; ++cp) {
      auto id = freq.LookupCodepointId(cp);
      targets.push_back({static_cast<uint32_t>(id), freq.ProbabilityForId(id)});
    }
    std::sort(targets.begin(), targets.end(),
              [](const TestTarget& a, const TestTarget& b) {
                return a.raw_id < b.raw_id;
              });
    size_t count = 0;
    bool ok = freq.ForEachSortedRowPair(
        static_cast<uint32_t>(id1), freq.ProbabilityForId(id1),
        absl::MakeConstSpan(targets), [](size_t) { return false; },
        [&](size_t, double) {
          ++count;
          return count < 4;
        });
    EXPECT_FALSE(ok);
    EXPECT_EQ(count, 4u);

    // Out-of-bounds row or target fails fast.
    EXPECT_THROW(
        freq.ForEachSortedRowPair(
            999, 0.1, absl::MakeConstSpan(targets),
            [](size_t) { return false; }, [](size_t, double) { return true; }),
        std::out_of_range);
    std::vector<TestTarget> oob_targets = {{999, 0.1}};
    EXPECT_THROW(
        freq.ForEachSortedRowPair(
            static_cast<uint32_t>(id1), 0.1, absl::MakeConstSpan(oob_targets),
            [](size_t) { return false; }, [](size_t, double) { return true; }),
        std::out_of_range);
  }

  // 2) Unigram-only dataset (empty row_offsets_).
  {
    UnicodeFrequencies freq{{{10, 10}, 5}, {{20, 20}, 10}, {{30, 30}, 15}};
    verify_all_rows(freq, {10, 20, 30});
  }

  // 3) Wide counts (counts64_) and wide col_ids (col_ids32_).
  {
    constexpr uint32_t kNumCps = 66000;
    constexpr uint64_t kWideCount = 5000000000ULL;
    UnicodeFrequenciesBuilder builder;
    for (uint32_t cp = 1; cp <= kNumCps; ++cp) {
      builder.Add(cp, cp, cp);
    }
    builder.Add(1, 50, kWideCount);
    builder.Add(1, kNumCps, 12345);
    builder.Add(50, kNumCps, 54321);
    UnicodeFrequencies freq = std::move(builder).Build();
    verify_all_rows(freq, {1, 2, 50, 1000, kNumCps - 1, kNumCps});
  }
}

TEST(UnicodeFrequenciesTest, PairsBoundedByUnigrams) {
  UnicodeFrequencies empty;
  EXPECT_TRUE(empty.PairsBoundedByUnigrams());

  UnicodeFrequencies valid{
      {{'a', 'a'}, 80}, {{'b', 'b'}, 60}, {{'c', 'c'}, 100},
      {{'a', 'b'}, 50}, {{'a', 'c'}, 80},
  };
  EXPECT_TRUE(valid.PairsBoundedByUnigrams());

  UnicodeFrequencies noisy{
      {{'a', 'a'}, 10},
      {{'b', 'b'}, 20},
      {{'c', 'c'}, 100},
      {{'a', 'b'}, 40},
  };
  EXPECT_FALSE(noisy.PairsBoundedByUnigrams());
}

}  // namespace ift::freq
