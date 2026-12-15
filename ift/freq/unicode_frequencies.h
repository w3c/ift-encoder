#ifndef IFT_FREQ_UNICODE_FREQUENCIES_H_
#define IFT_FREQ_UNICODE_FREQUENCIES_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "hb.h"
#include "ift/common/int_set.h"

namespace ift::freq {

class UnicodeFrequencies {
 public:
  enum class CodepointId : uint32_t {
    kInvalid = std::numeric_limits<uint32_t>::max(),
  };

  UnicodeFrequencies() = default;
  UnicodeFrequencies(UnicodeFrequencies&& other) = default;
  UnicodeFrequencies& operator=(UnicodeFrequencies&& other) = default;

  UnicodeFrequencies(
      std::initializer_list<std::pair<std::pair<uint32_t, uint32_t>, uint64_t>>
          frequencies);

  UnicodeFrequencies(const UnicodeFrequencies&) = delete;
  UnicodeFrequencies& operator=(const UnicodeFrequencies&) = delete;

  bool HasData() const { return max_count_ > 0; }

  // Returns true iff every pair probability satisfies
  // P(cp1, cp2) <= min(P(cp1), P(cp2)).
  bool PairsBoundedByUnigrams() const { return pairs_bounded_by_unigrams_; }

  absl::string_view Name() const { return name_; }

  // Looks up the compact internal id for codepoint `cp`, or
  // `CodepointId::kInvalid` if `cp` is not present in this dataset.
  CodepointId LookupCodepointId(uint32_t cp) const {
    auto it = cp_to_id_.find(cp);
    if (it == cp_to_id_.end()) {
      return CodepointId::kInvalid;
    }
    return static_cast<CodepointId>(it->second);
  }

  // Returns the probability of the codepoint with compact internal id `id`,
  // where `id` was returned by LookupCodepointId() (or
  // `CodepointId::kInvalid`).
  double ProbabilityForId(CodepointId id) const {
    if (max_count_ == 0) {
      return 0.0;
    }
    if (id != CodepointId::kInvalid) {
      uint32_t raw_id = static_cast<uint32_t>(id);
      if (has_unigram_.at(raw_id)) {
        return unigram_probs_.at(raw_id);
      }
    }
    return unknown_probability_;
  }

  // Returns the probability of codepoint cp occurring.
  double ProbabilityFor(uint32_t cp) const;

  // Returns the probability of codepoint pair (cp1, cp2) occurring.
  double ProbabilityFor(uint32_t cp1, uint32_t cp2) const;

  // Returns the probability of codepoint pair (cp1, cp2) occurring.
  // P1 and P2 are the pre-calculated unigram probabilities for cp1 and cp2
  // respectively.
  double ProbabilityFor(uint32_t cp1, uint32_t cp2, double p1, double p2) const;

  // Returns the probability of the codepoint pair with compact internal ids
  // (id1, id2) occurring, using pre-calculated unigram probabilities p1 and p2.
  // Either id may be `CodepointId::kInvalid`. Callers comparing two equal
  // unknown codepoints should check `cp1 == cp2` before calling this method.
  double ProbabilityForIds(CodepointId id1, CodepointId id2, double p1,
                           double p2) const {
    if (max_count_ == 0) {
      return 0.0;
    }

    if (id1 == CodepointId::kInvalid || id2 == CodepointId::kInvalid) {
      return p1 * p2;
    }

    uint32_t raw1 = static_cast<uint32_t>(id1);
    uint32_t raw2 = static_cast<uint32_t>(id2);
    if (raw1 > raw2) {
      std::swap(raw1, raw2);
    }

    // Bounds-check both ids (validates both since 0 <= raw1 <= raw2).
    (void)id_to_cp_.at(raw2);

    if (raw1 == raw2) {
      return p1;
    }

    if (row_offsets_.empty()) {
      return p1 * p2;
    }

    uint64_t begin = row_offsets_.at(raw1);
    uint64_t end = row_offsets_.at(static_cast<size_t>(raw1) + 1);
    if (begin == end) {
      return p1 * p2;
    }

    std::optional<uint64_t> count;
    if (!col_ids16_.empty()) {
      count = !counts32_.empty()
                  ? LookupCsrCount(col_ids16_, counts32_, begin, end, raw2)
                  : LookupCsrCount(col_ids16_, counts64_, begin, end, raw2);
    } else {
      count = !counts32_.empty()
                  ? LookupCsrCount(col_ids32_, counts32_, begin, end, raw2)
                  : LookupCsrCount(col_ids32_, counts64_, begin, end, raw2);
    }
    if (count.has_value()) {
      return static_cast<double>(*count) / max_count_double_;
    }

    // Since we don't have data on P(cp1 n cp2), just assume the probabilities
    // for P(cp1) and P(cp2) are independent:
    return p1 * p2;
  }

  // Scans the upper-triangular CSR row for valid `raw_row_id` (with unigram
  // probability `p1`) against `targets`, which must be sorted strictly
  // ascending by `raw_id` with every `target.raw_id > raw_row_id` and
  // `< id_to_cp_.size()`. For each index `k` where `!should_skip(k)`, invokes
  // `on_pair(k, p_ij)` and stops early returning false if `on_pair` returns
  // false.
  template <typename TargetT, typename SkipFn, typename PairFn>
  bool ForEachSortedRowPair(uint32_t raw_row_id, double p1,
                            absl::Span<const TargetT> targets,
                            SkipFn&& should_skip, PairFn&& on_pair) const {
    if (targets.empty()) {
      return true;
    }

    // Bounds-check row and maximum target id once upfront.
    (void)id_to_cp_.at(raw_row_id);
    (void)id_to_cp_.at(targets.back().raw_id);

    if (max_count_ == 0) {
      for (size_t k = 0; k < targets.size(); ++k) {
        if (!should_skip(k) && !on_pair(k, 0.0)) {
          return false;
        }
      }
      return true;
    }

    if (row_offsets_.empty()) {
      for (size_t k = 0; k < targets.size(); ++k) {
        if (!should_skip(k) && !on_pair(k, p1 * targets[k].unigram_prob)) {
          return false;
        }
      }
      return true;
    }

    uint64_t begin = row_offsets_.at(raw_row_id);
    uint64_t end = row_offsets_.at(static_cast<size_t>(raw_row_id) + 1);
    if (begin == end) {
      for (size_t k = 0; k < targets.size(); ++k) {
        if (!should_skip(k) && !on_pair(k, p1 * targets[k].unigram_prob)) {
          return false;
        }
      }
      return true;
    }

    if (!col_ids16_.empty()) {
      return !counts32_.empty()
                 ? ScanSortedRow(col_ids16_, counts32_, begin, end, p1, targets,
                                 should_skip, on_pair)
                 : ScanSortedRow(col_ids16_, counts64_, begin, end, p1, targets,
                                 should_skip, on_pair);
    }
    return !counts32_.empty()
               ? ScanSortedRow(col_ids32_, counts32_, begin, end, p1, targets,
                               should_skip, on_pair)
               : ScanSortedRow(col_ids32_, counts64_, begin, end, p1, targets,
                               should_skip, on_pair);
  }

  // Returns the probability of layout tag occurring.
  double ProbabilityForLayoutTag(hb_tag_t tag) const {
    // TODO(garretrieger): this is a temporary hack (just assumes all tags have
    // low probability) update this to actually hold and return real
    // frequency data.
    return 0.001;
  }

  // Returns the set of codepoints that frequency data is available for.
  //
  // Note: the result is recomputed on each call (O(number of covered
  // codepoints)), so avoid calling this inside a loop.
  ift::common::CodepointSet CoveredCodepoints() const;

 private:
  friend class UnicodeFrequenciesBuilder;

  template <typename ColT, typename CountT>
  static std::optional<uint64_t> LookupCsrCount(
      const std::vector<ColT>& col_ids, const std::vector<CountT>& counts,
      uint64_t row_begin, uint64_t row_end, uint32_t target_id) {
    ColT target = static_cast<ColT>(target_id);
    const ColT* row_begin_ptr = col_ids.data() + row_begin;
    const ColT* row_end_ptr = col_ids.data() + row_end;
    const ColT* it = std::lower_bound(row_begin_ptr, row_end_ptr, target);
    if (it != row_end_ptr && *it == target) {
      size_t idx = static_cast<size_t>(it - col_ids.data());
      return static_cast<uint64_t>(counts.at(idx));
    }
    return std::nullopt;
  }

  template <typename ColT, typename CountT, typename TargetT, typename SkipFn,
            typename PairFn>
  bool ScanSortedRow(const std::vector<ColT>& col_ids,
                     const std::vector<CountT>& counts, uint64_t row_begin,
                     uint64_t row_end, double p1,
                     absl::Span<const TargetT> targets, SkipFn&& should_skip,
                     PairFn&& on_pair) const {
    const ColT* col_base = col_ids.data();
    const ColT* row_it = col_base + row_begin;
    const ColT* row_end_ptr = col_base + row_end;
    const CountT* count_data = counts.data();
    for (size_t k = 0; k < targets.size(); ++k) {
      if (should_skip(k)) {
        continue;
      }
      ColT target = static_cast<ColT>(targets[k].raw_id);
      if (row_it < row_end_ptr && *row_it < target) {
        size_t remaining = static_cast<size_t>(row_end_ptr - row_it);
        size_t step = 1;
        while (step < remaining && row_it[step] < target) {
          step <<= 1;
        }
        const ColT* lo = row_it + (step >> 1) + 1;
        const ColT* hi = (step < remaining) ? (row_it + step + 1) : row_end_ptr;
        row_it = std::lower_bound(lo, hi, target);
      }
      double p_ij;
      if (row_it < row_end_ptr && *row_it == target) {
        p_ij = static_cast<double>(count_data[row_it - col_base]) /
               max_count_double_;
        ++row_it;
      } else {
        p_ij = p1 * targets[k].unigram_prob;
      }
      if (!on_pair(k, p_ij)) {
        return false;
      }
    }
    return true;
  }

  // Dense id -> codepoint table for codepoints present in this dataset (in
  // either unigrams or bigrams).
  std::vector<uint32_t> id_to_cp_;
  absl::flat_hash_map<uint32_t, uint32_t> cp_to_id_;

  // Per-id unigram data. has_unigram_[id] is 1 iff
  // a (cp, cp) unigram entry was present.
  std::vector<double> unigram_probs_;
  std::vector<uint8_t> has_unigram_;

  // Upper-triangular CSR storage for bigrams (id1 < id2).
  // `row_offsets_` is empty when there are no bigrams; otherwise has size
  // `id_to_cp_.size() + 1`.
  // Uses compact 16-bit column ids + 32-bit raw counts (6 bytes/entry) when
  // all ids fit in uint16_t and all counts fit in uint32_t, falling back to
  // 32-bit column ids and/or 64-bit counts otherwise.
  std::vector<uint64_t> row_offsets_;
  std::vector<uint16_t> col_ids16_;
  std::vector<uint32_t> col_ids32_;
  std::vector<uint32_t> counts32_;
  std::vector<uint64_t> counts64_;

  uint64_t max_count_ = 0;
  double max_count_double_ = 0.0;
  std::string name_;
  double unknown_probability_ = 1.0;
  bool pairs_bounded_by_unigrams_ = true;
};

class UnicodeFrequenciesBuilder {
 public:
  UnicodeFrequenciesBuilder(
      std::optional<ift::common::CodepointSet> filter = std::nullopt)
      : filter_(std::move(filter)) {}

  void SetName(absl::string_view value) { name_ = std::string(value); }

  // Add frequency data for the codepoint pair (cp1, cp2).
  // When cp1 == cp2 this supplies frequency for a single codepoint.
  void Add(uint32_t cp1, uint32_t cp2, uint64_t count);

  UnicodeFrequencies Build() &;
  UnicodeFrequencies Build() &&;

 private:
  struct CompactBigram {
    uint16_t id1;
    uint16_t id2;
    uint32_t count;
  };
  struct WideBigram {
    uint32_t id1;
    uint32_t id2;
    uint64_t count;
  };

  uint32_t GetOrAssignId(uint32_t cp);
  UnicodeFrequencies BuildImpl(bool consume);

  // Unigram counts (accumulated for all codepoints before filtering).
  absl::flat_hash_map<uint32_t, uint64_t> unigram_counts_;

  // Dense id mapping for all kept codepoints (unigrams and bigrams).
  absl::flat_hash_map<uint32_t, uint32_t> cp_to_id_;
  std::vector<uint32_t> id_to_cp_;

  std::vector<CompactBigram> compact_bigrams_;
  std::vector<WideBigram> wide_bigrams_;

  std::string name_;
  uint64_t max_count_ = 0;
  std::optional<ift::common::CodepointSet> filter_;
};

}  // namespace ift::freq

#endif  // IFT_FREQ_UNICODE_FREQUENCIES_H_