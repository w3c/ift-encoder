#ifndef IFT_FREQ_PROBABILITY_CALCULATOR_H_
#define IFT_FREQ_PROBABILITY_CALCULATOR_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "ift/common/int_set.h"
#include "ift/encoder/segment_list.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"

namespace ift::freq {

// Computes segment and merged-segment probabilities for a specific SegmentList,
// automatically tracking per-segment cache validity via SegmentList epochs.
class SegmentProbabilityCalculator {
 public:
  virtual ~SegmentProbabilityCalculator() = default;

  virtual ProbabilityBound ComputeProbability(
      ift::encoder::segment_index_t segment_index) const = 0;

  // Returns a lower bound on ComputeMergedProbability(S).Value() (and .Min())
  // for any superset S containing segment_index.
  //
  // Defaults to ComputeProbability(segment_index).Min(), which is monotone
  // under union for calculators like UnigramProbabilityCalculator.
  // Calculators whose Min() is not monotone under union should override this.
  virtual double ComputeMinMergedProbability(
      ift::encoder::segment_index_t segment_index) const {
    return ComputeProbability(segment_index).Min();
  }

  virtual ProbabilityBound ComputeMergedProbability(
      const ift::common::SegmentSet& segment_indices) const = 0;

  // Compute and return the probability bounds on a page intersecting
  // all of the input segments.
  virtual ProbabilityBound ComputeConjunctiveProbability(
      const std::vector<ProbabilityBound>& bounds) const = 0;

  // Computes the conjunctive probability of a list of disjunctive segment
  // clauses: (clauses[0]) AND (clauses[1]) AND ...
  virtual absl::StatusOr<ProbabilityBound> ComputeConjunctiveClauseProbability(
      absl::Span<const ift::common::SegmentSet> clauses) const {
    if (clauses.empty()) {
      return ProbabilityBound(1.0, 1.0);
    }
    std::vector<ProbabilityBound> bounds;
    bounds.reserve(clauses.size());
    for (const auto& segment_set : clauses) {
      size_t size = segment_set.size();
      if (size == 0) {
        return absl::InternalError("Unexpected empty disjunctive group.");
      }
      if (size > 1) {
        bounds.push_back(ComputeMergedProbability(segment_set));
      } else {
        bounds.push_back(ComputeProbability(*segment_set.min()));
      }
    }
    return ComputeConjunctiveProbability(bounds);
  }
};

class ProbabilityCalculator {
 public:
  virtual ~ProbabilityCalculator() = default;

  virtual absl::string_view Name() const = 0;

  virtual ift::common::CodepointSet CoveredCodepoints() const = 0;

  virtual ProbabilityBound ComputeProbability(uint32_t codepoint) const = 0;

  virtual ProbabilityBound ComputeProbability(
      const ift::encoder::SubsetDefinition& definition) const = 0;

  // Compute and return the probability bounds on a page intersecting
  // all of the input segments.
  virtual ProbabilityBound ComputeConjunctiveProbability(
      const std::vector<ProbabilityBound>& bounds) const = 0;

  // Clears any internal lookup caches held by this calculator.
  virtual void ClearCache() const {}

  // Returns a calculator bound to `calculator` and `segments`, holding shared
  // ownership of both.
  static absl::StatusOr<std::unique_ptr<SegmentProbabilityCalculator>>
  BindToSegments(std::shared_ptr<const ProbabilityCalculator> calculator,
                 std::shared_ptr<const ift::encoder::SegmentList> segments) {
    if (!calculator) {
      return absl::InvalidArgumentError("calculator must not be null.");
    }
    if (!segments) {
      return absl::InvalidArgumentError("segments must not be null.");
    }
    const ProbabilityCalculator* raw = calculator.get();
    return raw->BindToSegmentsImpl(std::move(calculator), std::move(segments));
  }

 protected:
  virtual absl::StatusOr<std::unique_ptr<SegmentProbabilityCalculator>>
  BindToSegmentsImpl(
      std::shared_ptr<const ProbabilityCalculator> self,
      std::shared_ptr<const ift::encoder::SegmentList> segments) const = 0;
};

}  // namespace ift::freq

#endif  // IFT_FREQ_PROBABILITY_CALCULATOR_H_
