#ifndef IFT_FREQ_BIGRAM_PROBABILITY_CALCULATOR_H_
#define IFT_FREQ_BIGRAM_PROBABILITY_CALCULATOR_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "hb.h"
#include "ift/common/int_set.h"
#include "ift/common/lru_cache.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/freq/probability_bound.h"
#include "ift/freq/probability_calculator.h"
#include "ift/freq/unicode_frequencies.h"

namespace ift::freq {

constexpr size_t BIGRAM_PROBABILITY_CACHE_SIZE = 150000;

class BigramSegmentProbabilityCalculator;
class BigramSharedBaseEvaluator;

// The BigramProbabilityCalculator uses unigram and bigram codepoint frequency
// data to compute probability bounds for codepoint sets. Unlike the unigram
// calculator this one does not assume independence between codepoints.
// As a result it will return a range of probability instead of a single value
// since we only have unigram and bigram frequency data which is not sufficient
// to compute the true probability.
class BigramProbabilityCalculator : public ProbabilityCalculator {
 public:
  explicit BigramProbabilityCalculator(
      UnicodeFrequencies frequencies,
      size_t max_cache_size = BIGRAM_PROBABILITY_CACHE_SIZE);

  absl::string_view Name() const override { return frequencies_.Name(); }

  ift::common::CodepointSet CoveredCodepoints() const override {
    return frequencies_.CoveredCodepoints();
  }

  ProbabilityBound ComputeProbability(uint32_t codepoint) const override {
    double p = frequencies_.ProbabilityFor(codepoint);
    return {p, p};
  }

  ProbabilityBound ComputeProbability(
      const ift::encoder::SubsetDefinition& definition) const override;

  ProbabilityBound ComputeConjunctiveProbability(
      const std::vector<ProbabilityBound>& bounds) const override;

  void ClearCache() const override { cache_.clear(); }

  size_t CacheSize() const { return cache_.size(); }

 protected:
  absl::StatusOr<std::unique_ptr<SegmentProbabilityCalculator>>
  BindToSegmentsImpl(
      std::shared_ptr<const ProbabilityCalculator> self,
      std::shared_ptr<const ift::encoder::SegmentList> segments) const override;

 private:
  friend class BigramSegmentProbabilityCalculator;
  friend class BigramSharedBaseEvaluator;

  struct BigramSegmentCacheEntry {
    ProbabilityBound codepoints_bound;
    ProbabilityBound bound;
    std::vector<uint32_t> cps;
    std::vector<UnicodeFrequencies::CodepointId> cp_ids;
    std::vector<double> unigram_probs;
    std::vector<double> partial_totals;
    double unigram_total = 0.0;
    double bigram_total = 0.0;
    double max_single_bound = 0.0;
    double max_pair_bound = 0.0;
    double monotone_min_bound = 0.0;
    bool saturated = false;
    bool has_feature_tags = false;
  };

  ProbabilityBound ApplyFeatureTags(
      const absl::btree_set<hb_tag_t>& feature_tags,
      ProbabilityBound codepoints_bound) const;

  BigramSegmentCacheEntry ComputeSegmentEntry(
      const ift::encoder::SubsetDefinition& definition) const;

  UnicodeFrequencies frequencies_;
  mutable ift::common::LruCache<ift::common::CodepointSet,
                                std::optional<ProbabilityBound>>
      cache_;
};

}  // namespace ift::freq

#endif  // IFT_FREQ_BIGRAM_PROBABILITY_CALCULATOR_H_
