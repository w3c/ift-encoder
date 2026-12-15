#include "ift/freq/unicode_frequencies.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "ift/common/int_set.h"

using ift::common::CodepointSet;

namespace ift::freq {
namespace {

template <typename CompactBigramT, typename WideBigramT>
std::vector<uint64_t> ComputeRowOffsets(
    size_t num_cps, const std::vector<CompactBigramT>& compact_bigrams,
    const std::vector<WideBigramT>& wide_bigrams) {
  std::vector<uint64_t> row_offsets(num_cps + 1, 0);
  // Bigrams in `compact_bigrams` and `wide_bigrams` already satisfy
  // `b.id1 < b.id2`.
  for (const auto& b : compact_bigrams) {
    row_offsets[b.id1 + 1]++;
  }
  for (const auto& b : wide_bigrams) {
    row_offsets[b.id1 + 1]++;
  }
  for (size_t i = 0; i < num_cps; ++i) {
    row_offsets[i + 1] += row_offsets[i];
  }
  return row_offsets;
}

template <typename ColT, typename CountT, typename CompactBigramT,
          typename WideBigramT>
void ScatterBigrams(const std::vector<uint64_t>& row_offsets,
                    const std::vector<CompactBigramT>& compact_bigrams,
                    const std::vector<WideBigramT>& wide_bigrams,
                    std::vector<ColT>& col_ids, std::vector<CountT>& counts) {
  const size_t total_bigrams = compact_bigrams.size() + wide_bigrams.size();
  col_ids.resize(total_bigrams);
  counts.resize(total_bigrams);

  std::vector<uint64_t> write_pos(row_offsets.begin(), row_offsets.end() - 1);
  auto scatter = [&](uint32_t id1, uint32_t id2, uint64_t count) {
    uint64_t pos = write_pos[id1]++;
    col_ids[pos] = static_cast<ColT>(id2);
    counts[pos] = static_cast<CountT>(count);
  };
  for (const auto& b : compact_bigrams) {
    scatter(b.id1, b.id2, b.count);
  }
  for (const auto& b : wide_bigrams) {
    scatter(b.id1, b.id2, b.count);
  }
}

struct CompactState {
  size_t start_row = 0;
  uint64_t compacted_pos = 0;
  bool has_duplicates = false;
};

// Sorts each row by column id, merges duplicate pairs, and compacts in place.
// If `CountT` is `uint32_t` and a row's merged sum overflows `UINT32_MAX`,
// leaves that row unmodified, records `state.start_row = row`, and returns
// false so the caller can promote `counts` to `uint64_t` and resume.
template <typename ColT, typename CountT>
bool SortAndCompactRows(std::vector<uint64_t>& row_offsets,
                        std::vector<ColT>& col_ids, std::vector<CountT>& counts,
                        uint64_t& final_max_count, CompactState& state) {
  const size_t num_cps = row_offsets.size() - 1;
  std::vector<std::pair<ColT, uint64_t>> row_buf;

  for (size_t row = state.start_row; row < num_cps; ++row) {
    uint64_t row_begin = row_offsets[row];
    uint64_t row_end = row_offsets[row + 1];
    if (row_begin == row_end) {
      row_offsets[row] = state.compacted_pos;
      continue;
    }

    row_buf.clear();
    row_buf.reserve(row_end - row_begin);
    for (uint64_t pos = row_begin; pos < row_end; ++pos) {
      row_buf.emplace_back(col_ids[pos], static_cast<uint64_t>(counts[pos]));
    }
    std::sort(row_buf.begin(), row_buf.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    size_t out_len = 0;
    bool row_has_duplicates = false;
    for (const auto& entry : row_buf) {
      if (out_len > 0 && row_buf[out_len - 1].first == entry.first) {
        row_buf[out_len - 1].second += entry.second;
        row_has_duplicates = true;
      } else {
        row_buf[out_len++] = entry;
      }
    }

    if constexpr (std::is_same_v<CountT, uint32_t>) {
      constexpr uint64_t kMaxU32 = std::numeric_limits<uint32_t>::max();
      for (size_t i = 0; i < out_len; ++i) {
        if (row_buf[i].second > kMaxU32) {
          state.start_row = row;
          return false;
        }
      }
    }

    row_offsets[row] = state.compacted_pos;
    state.has_duplicates |= row_has_duplicates;
    for (size_t i = 0; i < out_len; ++i) {
      uint64_t cnt = row_buf[i].second;
      if (cnt > final_max_count) {
        final_max_count = cnt;
      }
      col_ids[state.compacted_pos] = row_buf[i].first;
      counts[state.compacted_pos] = static_cast<CountT>(cnt);
      state.compacted_pos++;
    }
  }
  row_offsets[num_cps] = state.compacted_pos;

  if (state.has_duplicates) {
    col_ids.resize(state.compacted_pos);
    col_ids.shrink_to_fit();
    counts.resize(state.compacted_pos);
    counts.shrink_to_fit();
  }
  return true;
}

template <typename ColT, typename CompactBigramT, typename WideBigramT>
void BuildCsrWithColType(std::vector<uint64_t>& row_offsets,
                         std::vector<CompactBigramT>& compact_bigrams,
                         std::vector<WideBigramT>& wide_bigrams, bool consume,
                         bool use_u32_counts, std::vector<ColT>& col_ids,
                         std::vector<uint32_t>& counts32,
                         std::vector<uint64_t>& counts64,
                         uint64_t& final_max_count) {
  auto free_staging = [&]() {
    if (consume) {
      std::vector<CompactBigramT>().swap(compact_bigrams);
      std::vector<WideBigramT>().swap(wide_bigrams);
    }
  };

  if (!use_u32_counts) {
    ScatterBigrams(row_offsets, compact_bigrams, wide_bigrams, col_ids,
                   counts64);
    free_staging();
    CompactState state;
    SortAndCompactRows(row_offsets, col_ids, counts64, final_max_count, state);
    return;
  }

  ScatterBigrams(row_offsets, compact_bigrams, wide_bigrams, col_ids, counts32);
  free_staging();

  CompactState state;
  if (!SortAndCompactRows(row_offsets, col_ids, counts32, final_max_count,
                          state)) {
    counts64.assign(counts32.begin(), counts32.end());
    std::vector<uint32_t>().swap(counts32);
    SortAndCompactRows(row_offsets, col_ids, counts64, final_max_count, state);
  }
}

}  // namespace

uint32_t UnicodeFrequenciesBuilder::GetOrAssignId(uint32_t cp) {
  auto [it, inserted] = cp_to_id_.emplace(cp, id_to_cp_.size());
  if (inserted) {
    id_to_cp_.push_back(cp);
  }
  return it->second;
}

void UnicodeFrequenciesBuilder::Add(uint32_t cp1, uint32_t cp2,
                                    uint64_t count) {
  if (cp1 == cp2) {
    uint64_t& freq = unigram_counts_[cp1];
    freq += count;
    if (freq > max_count_) {
      max_count_ = freq;
    }
    if (!filter_.has_value() || filter_->contains(cp1)) {
      GetOrAssignId(cp1);
    }
    return;
  }

  if (count > max_count_) {
    max_count_ = count;
  }

  if (filter_.has_value() &&
      (!filter_->contains(cp1) || !filter_->contains(cp2))) {
    return;
  }

  uint32_t id1 = GetOrAssignId(cp1);
  uint32_t id2 = GetOrAssignId(cp2);
  if (id1 > id2) {
    std::swap(id1, id2);
  }

  constexpr uint32_t kMaxU16 = std::numeric_limits<uint16_t>::max();
  constexpr uint64_t kMaxU32 = std::numeric_limits<uint32_t>::max();
  if (id1 <= kMaxU16 && id2 <= kMaxU16 && count <= kMaxU32) {
    compact_bigrams_.push_back({static_cast<uint16_t>(id1),
                                static_cast<uint16_t>(id2),
                                static_cast<uint32_t>(count)});
  } else {
    wide_bigrams_.push_back({id1, id2, count});
  }
}

UnicodeFrequencies UnicodeFrequenciesBuilder::Build() & {
  return BuildImpl(/*consume=*/false);
}

UnicodeFrequencies UnicodeFrequenciesBuilder::Build() && {
  return BuildImpl(/*consume=*/true);
}

UnicodeFrequencies UnicodeFrequenciesBuilder::BuildImpl(bool consume) {
  UnicodeFrequencies result;
  result.name_ = consume ? std::move(name_) : name_;
  if (max_count_ == 0) {
    return result;
  }

  if (consume) {
    result.id_to_cp_ = std::move(id_to_cp_);
    result.cp_to_id_ = std::move(cp_to_id_);
  } else {
    result.id_to_cp_ = id_to_cp_;
    result.cp_to_id_ = cp_to_id_;
  }
  const size_t num_cps = result.id_to_cp_.size();

  uint64_t final_max_count = max_count_;
  const size_t total_bigrams = compact_bigrams_.size() + wide_bigrams_.size();
  if (total_bigrams > 0) {
    constexpr uint32_t kMaxU16 = std::numeric_limits<uint16_t>::max();
    constexpr uint64_t kMaxU32 = std::numeric_limits<uint32_t>::max();
    const bool use_u16_cols = (num_cps - 1) <= kMaxU16;
    const bool use_u32_counts =
        std::none_of(wide_bigrams_.begin(), wide_bigrams_.end(),
                     [](const WideBigram& b) { return b.count > kMaxU32; });

    result.row_offsets_ =
        ComputeRowOffsets(num_cps, compact_bigrams_, wide_bigrams_);

    if (use_u16_cols) {
      BuildCsrWithColType(result.row_offsets_, compact_bigrams_, wide_bigrams_,
                          consume, use_u32_counts, result.col_ids16_,
                          result.counts32_, result.counts64_, final_max_count);
    } else {
      BuildCsrWithColType(result.row_offsets_, compact_bigrams_, wide_bigrams_,
                          consume, use_u32_counts, result.col_ids32_,
                          result.counts32_, result.counts64_, final_max_count);
    }
  }

  result.max_count_ = final_max_count;
  result.max_count_double_ = static_cast<double>(final_max_count);
  result.unknown_probability_ = 1.0 / result.max_count_double_;
  result.unigram_probs_.assign(num_cps, 0.0);
  result.has_unigram_.assign(num_cps, 0);
  for (const auto& [cp, count] : unigram_counts_) {
    if (filter_.has_value() && !filter_->contains(cp)) {
      continue;
    }
    uint32_t id = result.cp_to_id_.at(cp);
    result.has_unigram_[id] = 1;
    result.unigram_probs_[id] =
        static_cast<double>(count) / result.max_count_double_;
  }
  if (consume) {
    unigram_counts_ = absl::flat_hash_map<uint32_t, uint64_t>();
  }

  if (!result.row_offsets_.empty()) {
    auto check_csr = [&](const auto& col_ids, const auto& counts) {
      for (size_t id1 = 0; id1 < num_cps; ++id1) {
        double p1 = result.has_unigram_[id1] ? result.unigram_probs_[id1]
                                             : result.unknown_probability_;
        uint64_t begin = result.row_offsets_[id1];
        uint64_t end = result.row_offsets_[id1 + 1];
        for (uint64_t idx = begin; idx < end; ++idx) {
          uint32_t id2 = static_cast<uint32_t>(col_ids[idx]);
          double p2 = result.has_unigram_[id2] ? result.unigram_probs_[id2]
                                               : result.unknown_probability_;
          double p_ij =
              static_cast<double>(counts[idx]) / result.max_count_double_;
          if (p_ij > p1 || p_ij > p2) {
            return false;
          }
        }
      }
      return true;
    };
    if (!result.col_ids16_.empty()) {
      result.pairs_bounded_by_unigrams_ =
          !result.counts32_.empty()
              ? check_csr(result.col_ids16_, result.counts32_)
              : check_csr(result.col_ids16_, result.counts64_);
    } else {
      result.pairs_bounded_by_unigrams_ =
          !result.counts32_.empty()
              ? check_csr(result.col_ids32_, result.counts32_)
              : check_csr(result.col_ids32_, result.counts64_);
    }
  }

  return result;
}

UnicodeFrequencies::UnicodeFrequencies(
    std::initializer_list<std::pair<std::pair<uint32_t, uint32_t>, uint64_t>>
        frequencies) {
  UnicodeFrequenciesBuilder builder;
  for (const auto& pair : frequencies) {
    builder.Add(pair.first.first, pair.first.second, pair.second);
  }
  *this = std::move(builder).Build();
}

double UnicodeFrequencies::ProbabilityFor(uint32_t cp) const {
  if (max_count_ == 0) {
    return 0.0;
  }
  return ProbabilityForId(LookupCodepointId(cp));
}

double UnicodeFrequencies::ProbabilityFor(uint32_t cp1, uint32_t cp2) const {
  return ProbabilityFor(cp1, cp2, ProbabilityFor(cp1), ProbabilityFor(cp2));
}

double UnicodeFrequencies::ProbabilityFor(uint32_t cp1, uint32_t cp2, double p1,
                                          double p2) const {
  if (max_count_ == 0) {
    return 0.0;
  }

  if (cp1 == cp2) {
    return p1;
  }

  CodepointId id1 = LookupCodepointId(cp1);
  if (id1 == CodepointId::kInvalid) {
    return p1 * p2;
  }
  CodepointId id2 = LookupCodepointId(cp2);
  if (id2 == CodepointId::kInvalid) {
    return p1 * p2;
  }

  return ProbabilityForIds(id1, id2, p1, p2);
}

CodepointSet UnicodeFrequencies::CoveredCodepoints() const {
  CodepointSet out;
  for (size_t i = 0; i < id_to_cp_.size(); ++i) {
    if (has_unigram_[i]) {
      out.insert(id_to_cp_[i]);
    }
  }
  return out;
}

}  // namespace ift::freq