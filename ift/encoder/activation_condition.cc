#include "ift/encoder/activation_condition.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/inlined_vector.h"
#include "absl/hash/hash.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "ift/common/int_set.h"
#include "ift/common/try.h"
#include "ift/encoder/entry_graph.h"
#include "ift/encoder/subset_definition.h"
#include "ift/encoder/types.h"
#include "ift/freq/probability_bound.h"
#include "ift/proto/patch_encoding.h"
#include "ift/proto/patch_map.h"

using ift::config::ActivationConditionProto;
using ift::config::SegmentsProto;

using absl::btree_set;
using absl::flat_hash_map;
using absl::Span;
using absl::Status;
using absl::StatusOr;
using absl::StrCat;
using ift::common::IntSet;
using ift::common::SegmentSet;
using ift::freq::ProbabilityBound;
using ift::freq::SegmentProbabilityCalculator;
using ift::proto::GLYPH_KEYED;
using ift::proto::PatchEncoding;
using ift::proto::PatchMap;

namespace ift::encoder {

void PrintTo(const ActivationCondition& c, std::ostream* os) {
  *os << c.ToString();
}

static void Simplify(std::vector<SegmentSet>& conditions);

ActivationCondition ActivationCondition::True(patch_id_t activated) {
  ActivationCondition condition;
  condition.activated_ = {activated};
  condition.conditions_ = {};
  condition.is_exclusive_ = false;
  return condition;
}

ActivationCondition ActivationCondition::exclusive_segment(
    segment_index_t index, patch_id_t activated) {
  ActivationCondition condition;
  condition.activated_ = {activated};
  condition.conditions_ = {{index}};
  condition.is_exclusive_ = true;
  return condition;
}

ActivationCondition ActivationCondition::and_segments(
    const SegmentSet& segments, patch_id_t activated) {
  ActivationCondition conditions;
  conditions.activated_ = {activated};

  conditions.conditions_.reserve(segments.size());
  for (auto id : segments) {
    conditions.conditions_.push_back(SegmentSet{id});
  }

  return conditions;
}

ActivationCondition ActivationCondition::or_segments(const SegmentSet& segments,
                                                     patch_id_t activated) {
  ActivationCondition conditions;
  conditions.activated_ = {activated};
  conditions.conditions_.push_back(segments);

  return conditions;
}

ActivationCondition ActivationCondition::composite_condition(
    absl::Span<const SegmentSet> groups, patch_id_t activated) {
  ActivationCondition conditions;
  conditions.activated_ = {activated};
  for (const auto& group : groups) {
    conditions.conditions_.push_back(group);
  }

  Simplify(conditions.conditions_);

  return conditions;
}

ActivationCondition ActivationCondition::clear_exclusive(
    ActivationCondition&& condition) {
  ActivationCondition updated(std::move(condition));
  updated.is_exclusive_ = false;
  updated.cached_hash_ = std::nullopt;
  return updated;
}

namespace {

void SimplifyToSortedIndices(absl::Span<const SegmentSet> clauses,
                             bool can_have_subsets,
                             absl::InlinedVector<uint32_t, 32>& out_indices) {
  out_indices.clear();
  size_t n = clauses.size();
  if (n == 0) {
    return;
  }
  if (n == 1) {
    out_indices.push_back(0);
    return;
  }
  if (!can_have_subsets) {
    out_indices.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
      out_indices.push_back(i);
    }
    std::sort(out_indices.begin(), out_indices.end(),
              [&](uint32_t a, uint32_t b) { return clauses[a] < clauses[b]; });
    return;
  }
  if (n == 2) {
    if (clauses[0].size() <= clauses[1].size()) {
      if (clauses[0].is_subset_of(clauses[1])) {
        out_indices.push_back(0);
        return;
      }
    } else if (clauses[1].is_subset_of(clauses[0])) {
      out_indices.push_back(1);
      return;
    }
    if (clauses[1] < clauses[0]) {
      out_indices.push_back(1);
      out_indices.push_back(0);
    } else {
      out_indices.push_back(0);
      out_indices.push_back(1);
    }
    return;
  }

  // Conditions can be simplified by removing duplicate and/or subset
  // sub-conditions. For example if one sub-condition is a subset of another
  // ((s1) AND (s1 or s2)), then the larger sub-condition (s1 or s2) is not
  // necessary and can be dropped.

  // Sort by size to ensure that if A is a subset of B, then A comes before B.
  absl::InlinedVector<uint32_t, 32> order(n);
  for (uint32_t i = 0; i < n; ++i) {
    order[i] = i;
  }
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
    return clauses[a].size() < clauses[b].size();
  });

  // TODO(garretrieger): a possibly faster approach is to keep a "minimal sets"
  // list and check if each condition is a superset of anything in that list.
  // This could utilize a set trie to speed up the check. We would be able to do
  // the processing in a single pass and not require the cleanup loop. size() ==
  // 1 sub groups can be special cased in this approach too.
  absl::InlinedVector<uint8_t, 32> redundant(n, 0);
  for (size_t i = 0; i < n; ++i) {
    if (redundant[i]) continue;
    for (size_t j = i + 1; j < n; ++j) {
      if (redundant[j]) continue;
      if (clauses[order[i]].is_subset_of(clauses[order[j]])) {
        redundant[j] = 1;
      }
    }
  }

  out_indices.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    if (!redundant[i]) {
      out_indices.push_back(order[i]);
    }
  }
  std::sort(out_indices.begin(), out_indices.end(),
            [&](uint32_t a, uint32_t b) { return clauses[a] < clauses[b]; });
}

}  // namespace

static void Simplify(std::vector<SegmentSet>& conditions) {
  if (conditions.size() <= 1) {
    return;
  }

  absl::InlinedVector<uint32_t, 32> sorted_indices;
  SimplifyToSortedIndices(conditions, /*can_have_subsets=*/true,
                          sorted_indices);
  if (sorted_indices.size() == conditions.size() &&
      std::is_sorted(sorted_indices.begin(), sorted_indices.end())) {
    return;
  }

  std::vector<SegmentSet> simplified;
  simplified.reserve(sorted_indices.size());
  for (uint32_t index : sorted_indices) {
    simplified.push_back(std::move(conditions[index]));
  }
  conditions = std::move(simplified);
}

ActivationCondition ActivationCondition::And(const ActivationCondition& a,
                                             const ActivationCondition& b) {
  bool a_exclusive = a.IsExclusive() || a.IsAlwaysTrue();
  bool b_exclusive = b.IsExclusive() || b.IsAlwaysTrue();

  ActivationCondition condition = a;
  condition.conditions_.insert(condition.conditions_.end(),
                               b.conditions().begin(), b.conditions().end());
  Simplify(condition.conditions_);
  condition.is_exclusive_ = a_exclusive && b_exclusive && condition.IsUnitary();
  condition.cached_hash_ = std::nullopt;
  return condition;
}

namespace {

// A conjunction of disjunctive segment clauses: (c_0) AND (c_1) AND ...
using CnfClauses = std::vector<SegmentSet>;

bool IsSubsetOf(const SegmentSet& small, const SegmentSet& large) {
  if (small.size() == 1) {
    return large.contains(*small.min());
  }
  return small.is_subset_of(large);
}

bool AnyClauseIsSubsetOf(Span<const SegmentSet> clauses,
                         const SegmentSet& superset) {
  for (const SegmentSet& clause : clauses) {
    if (IsSubsetOf(clause, superset)) {
      return true;
    }
  }
  return false;
}

void UnionIntoDisjunction(SegmentSet& target, const SegmentSet& addition) {
  if (addition.size() == 1) {
    target.insert(*addition.min());
  } else {
    target.union_set(addition);
  }
}

// Moves any clause in `candidates` that is a strict superset of some clause in
// `others` directly into `out`, leaving only non-subsumed clauses in
// `candidates`. If `b_j ⊂ a_i`, then `(a_i OR b_j) = a_i`, which subsumes all
// other cross-product clauses `(a_i OR b_k)`.
void MoveSupersetClausesToOut(std::vector<const SegmentSet*>& candidates,
                              Span<const SegmentSet* const> others,
                              CnfClauses& out) {
  size_t write = 0;
  for (const SegmentSet* c : candidates) {
    size_t c_size = c->size();
    bool subsumed = false;
    for (const SegmentSet* other : others) {
      if (other->size() < c_size && IsSubsetOf(*other, *c)) {
        subsumed = true;
        break;
      }
    }
    if (subsumed) {
      out.push_back(*c);
    } else {
      candidates[write++] = c;
    }
  }
  candidates.resize(write);
}

// It's assumed that a_unique and b_unique don't share any identical clauses.
// Return true if Or(a_unique, b_unique) can produced new clauses that are subsets
// of each other.
static bool CanProduceSubsets(
  const std::vector<const SegmentSet*>& a_unique,
  const std::vector<const SegmentSet*>& b_unique) {

  if (a_unique.size() != 1 && b_unique.size() != 1) {
    // We only handle the special case where one side has 1 clause.
    return true;
  }

  const SegmentSet* single =
      (b_unique.size() == 1) ? b_unique[0] : a_unique[0];
  const auto& many = (b_unique.size() == 1) ? a_unique : b_unique;
  if (single->size() == 1) {
    segment_index_t seg = *single->min();
    for (const SegmentSet* m : many) {
      if (m->contains(seg)) {
        return true;
      }
    }
  } else {
    for (const SegmentSet* m : many) {
      if (m->intersects(*single)) {
        return true;
      }
    }
  }

  return false;
}

CnfClauses OrClauses(const CnfClauses& a, const CnfClauses& b) {
  if (a.size() == 1 && b.size() == 1) {
    const SegmentSet* larger = &a[0];
    const SegmentSet* smaller = &b[0];
    if (smaller->size() > larger->size()) {
      std::swap(larger, smaller);
    }
    SegmentSet combined = *larger;
    UnionIntoDisjunction(combined, *smaller);
    return {std::move(combined)};
  }

  // If one side is a single clause B and any clause C_i of the other side is a
  // subset of B, then that multi-clause side implies B, so (B OR other) == B.
  if (a.size() == 1 && AnyClauseIsSubsetOf(b, a[0])) {
    return a;
  }
  if (b.size() == 1 && AnyClauseIsSubsetOf(a, b[0])) {
    return b;
  }

  // The general approach to doing Or combination is to create a cross product
  // of the sub groups from a and b. However, for any sub groups of a and b that
  // are identical as an optimization we can exclude them from the cross product
  // since:  (I AND A) or (I AND B) = I AND (A OR B)
  //
  // The (I or B), (I or A) subgroups get eliminated as supersets of I.
  //
  // So first pull out identical subgroups shared between a and b,
  // we can do this in a single pass since activation conditions always store
  // their conditions sorted internally.

  CnfClauses out;
  std::vector<const SegmentSet*> a_unique;
  a_unique.reserve(a.size());
  std::vector<const SegmentSet*> b_unique;
  b_unique.reserve(b.size());

  auto a_it = a.begin();
  auto b_it = b.begin();

  while (a_it != a.end() && b_it != b.end()) {
    if (*a_it == *b_it) {
      out.push_back(*a_it);
      a_it++;
      b_it++;
    } else if (*a_it < *b_it) {
      a_unique.push_back(&*a_it);
      a_it++;
    } else {
      b_unique.push_back(&*b_it);
      b_it++;
    }
  }

  while (a_it != a.end()) {
    a_unique.push_back(&*a_it);
    a_it++;
  }
  while (b_it != b.end()) {
    b_unique.push_back(&*b_it);
    b_it++;
  }

  if (a_unique.empty() || b_unique.empty()) {
    // If either of the unique sets are empty then the cross product will be
    // empty. We can skip cross product calc and simplification since the
    // identical clauses are pulled only from a and b which both are already
    // simplified.
    return out;
  }

  MoveSupersetClausesToOut(a_unique, b_unique, out);
  MoveSupersetClausesToOut(b_unique, a_unique, out);

  if (a_unique.empty() || b_unique.empty()) {
    std::sort(out.begin(), out.end());
    return out;
  }

  // If no clauses were moved to `out` and one side has a single clause that is
  // disjoint from every clause on the other side, then since the other side is
  // already minimal (no clause is a subset of another), adding the disjoint
  // clause to every clause preserves minimality and we only need to sort.
  bool can_have_subsets = true;
  if (out.empty()) {
    can_have_subsets = CanProduceSubsets(a_unique, b_unique);
  }

  out.reserve(out.size() + a_unique.size() * b_unique.size());
  for (const auto* a_group : a_unique) {
    for (const auto* b_group : b_unique) {
      if (a_group->size() < b_group->size()) {
        SegmentSet combined_group = *b_group;
        UnionIntoDisjunction(combined_group, *a_group);
        out.push_back(std::move(combined_group));
      } else {
        SegmentSet combined_group = *a_group;
        UnionIntoDisjunction(combined_group, *b_group);
        out.push_back(std::move(combined_group));
      }
    }
  }
  if (can_have_subsets) {
    Simplify(out);
  } else {
    std::sort(out.begin(), out.end());
  }
  return out;
}

Status ValidateOrAllInputs(Span<const ActivationCondition* const> conditions) {
  if (conditions.empty()) {
    return absl::InvalidArgumentError("OrAll requires at least one condition.");
  }
  for (const ActivationCondition* c : conditions) {
    if (c == nullptr) {
      return absl::InvalidArgumentError(
          "OrAll received a null condition pointer.");
    }
  }
  return absl::OkStatus();
}

bool AnyConditionIsAlwaysTrue(
    Span<const ActivationCondition* const> conditions) {
  return std::any_of(
      conditions.begin(), conditions.end(),
      [](const ActivationCondition* c) { return c->IsAlwaysTrue(); });
}

template <typename ClausesRange>
size_t HashClauses(const ClausesRange& clauses) {
  size_t h = absl::HashOf(clauses.size());
  for (const SegmentSet& s : clauses) {
    h = absl::HashOf(h, s.Hash());
  }
  return h;
}

struct ClauseSpanHash {
  size_t operator()(Span<const SegmentSet> clauses) const {
    return HashClauses(clauses);
  }
};

struct ClauseSpanEq {
  bool operator()(Span<const SegmentSet> a, Span<const SegmentSet> b) const {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
  }
};

struct PartitionedClauses {
  std::vector<const SegmentSet*> single_clauses;
  std::vector<Span<const SegmentSet>> multi_clauses;

  void Deduplicate() {
    if (multi_clauses.size() <= 1) {
      return;
    }
    absl::flat_hash_set<Span<const SegmentSet>, ClauseSpanHash, ClauseSpanEq>
        seen;
    seen.reserve(multi_clauses.size());
    size_t out = 0;
    for (size_t i = 0; i < multi_clauses.size(); ++i) {
      if (seen.insert(multi_clauses[i]).second) {
        multi_clauses[out++] = multi_clauses[i];
      }
    }
    multi_clauses.resize(out);
  }
};

PartitionedClauses PartitionClauses(
    Span<const ActivationCondition* const> conditions) {
  PartitionedClauses partitioned;
  partitioned.single_clauses.reserve(conditions.size());
  partitioned.multi_clauses.reserve(conditions.size());
  for (const ActivationCondition* c : conditions) {
    if (c->conditions().size() == 1) {
      partitioned.single_clauses.push_back(&c->conditions()[0]);
    } else {
      partitioned.multi_clauses.push_back(c->conditions());
    }
  }
  partitioned.Deduplicate();
  return partitioned;
}

SegmentSet UnionSingleClauses(Span<const SegmentSet* const> single_clauses) {
  if (single_clauses.empty()) {
    return SegmentSet();
  }
  if (single_clauses.size() == 1) {
    return *single_clauses.at(0);
  }
  const SegmentSet* largest =
      *std::max_element(single_clauses.begin(), single_clauses.end(),
                        [](const SegmentSet* a, const SegmentSet* b) {
                          return a->size() < b->size();
                        });
  SegmentSet combined = *largest;
  for (const SegmentSet* clause : single_clauses) {
    if (clause != largest) {
      UnionIntoDisjunction(combined, *clause);
    }
  }
  return combined;
}

void CofactorTerm(CnfClauses& term, const SegmentSet& base_disjunction) {
  bool modified = false;
  for (SegmentSet& clause : term) {
    if (clause.intersects(base_disjunction)) {
      clause.subtract(base_disjunction);
      modified = true;
    }
  }
  if (modified) {
    Simplify(term);
  }
}

// Extracts any segments present in every clause of `clauses` (`∩_k C_k`) into
// `base_disjunction`: `(I OR C'_0) AND ... AND (I OR C'_m) == I OR (C'_0 AND
// ... AND C'_m)`.
void ExtractClauseIntersection(Span<const SegmentSet> clauses,
                               SegmentSet& base_disjunction) {
  if (clauses.size() < 2) {
    return;
  }
  size_t min_idx = 0;
  for (size_t i = 1; i < clauses.size(); ++i) {
    if (clauses[i].size() < clauses[min_idx].size()) {
      min_idx = i;
    }
  }
  const SegmentSet& smallest = clauses[min_idx];
  if (smallest.empty()) {
    return;
  }
  if (smallest.size() == 1) {
    auto elem = *smallest.min();
    if (base_disjunction.contains(elem)) {
      return;
    }
    for (size_t i = 0; i < clauses.size(); ++i) {
      if (i != min_idx && !clauses[i].contains(elem)) {
        return;
      }
    }
    base_disjunction.insert(elem);
    return;
  }

  // Avoid allocating a SegmentSet copy when the first pair is already disjoint,
  // or when `smallest` is already contained in `base_disjunction`.
  size_t first_other = (min_idx == 0) ? 1 : 0;
  if (!smallest.intersects(clauses[first_other]) ||
      (!base_disjunction.empty() && smallest.is_subset_of(base_disjunction))) {
    return;
  }

  SegmentSet common = smallest;
  common.intersect(clauses[first_other]);
  for (size_t i = 0; i < clauses.size() && !common.empty(); ++i) {
    if (i == min_idx || i == first_other) {
      continue;
    }
    common.intersect(clauses[i]);
  }
  if (!common.empty()) {
    UnionIntoDisjunction(base_disjunction, common);
  }
}

void ExtractMultiClauseIntersections(
    Span<const Span<const SegmentSet>> multi_clauses,
    SegmentSet& base_disjunction) {
  for (Span<const SegmentSet> mc : multi_clauses) {
    ExtractClauseIntersection(mc, base_disjunction);
  }
}

// Drops multi-clause terms that imply (are absorbed into) `base_disjunction`
// and cofactors remaining terms against `base_disjunction`. Because
// ExtractMultiClauseIntersections() already hoisted each term's clause
// intersection into `base_disjunction`, no surviving term can collapse to a
// single clause here.
std::vector<CnfClauses> AbsorbAndCofactorTerms(
    Span<const Span<const SegmentSet>> multi_clauses,
    const SegmentSet& base_disjunction) {
  std::vector<CnfClauses> terms;
  terms.reserve(multi_clauses.size());
  if (base_disjunction.empty()) {
    for (Span<const SegmentSet> mc : multi_clauses) {
      terms.emplace_back(mc.begin(), mc.end());
    }
    return terms;
  }

  for (Span<const SegmentSet> mc : multi_clauses) {
    if (!AnyClauseIsSubsetOf(mc, base_disjunction)) {
      CnfClauses term(mc.begin(), mc.end());
      CofactorTerm(term, base_disjunction);
      terms.push_back(std::move(term));
    }
  }
  return terms;
}

struct CnfClausesPtrHash {
  size_t operator()(const CnfClauses* clauses) const {
    return HashClauses(*clauses);
  }
};

struct CnfClausesPtrEq {
  bool operator()(const CnfClauses* a, const CnfClauses* b) const {
    return *a == *b;
  }
};

void Deduplicate(std::vector<CnfClauses>& terms) {
  if (terms.size() <= 1) {
    return;
  }
  absl::flat_hash_set<const CnfClauses*, CnfClausesPtrHash, CnfClausesPtrEq>
      seen;
  seen.reserve(terms.size());
  std::vector<size_t> keep_indices;
  keep_indices.reserve(terms.size());
  for (size_t i = 0; i < terms.size(); ++i) {
    if (seen.insert(&terms[i]).second) {
      keep_indices.push_back(i);
    }
  }
  if (keep_indices.size() == terms.size()) {
    return;
  }
  for (size_t out = 0; out < keep_indices.size(); ++out) {
    size_t src = keep_indices[out];
    if (out != src) {
      terms[out] = std::move(terms[src]);
    }
  }
  terms.resize(keep_indices.size());
}

// Strict total order over SegmentSets that resolves equal sets (via cached
// hash) and differing sizes in O(1) before walking elements via `operator<`.
bool SegmentSetLessFast(const SegmentSet& a, const SegmentSet& b) {
  if (a == b) {
    return false;
  }
  if (a.size() != b.size()) {
    return a.size() < b.size();
  }
  return a < b;
}

bool CnfClausesLessFast(const CnfClauses& a, const CnfClauses& b) {
  if (a.size() != b.size()) {
    return a.size() < b.size();
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i] == b[i]) {
      continue;
    }
    return SegmentSetLessFast(a[i], b[i]);
  }
  return false;
}

bool TermContainsClause(const CnfClauses& term, const SegmentSet& clause) {
  for (const SegmentSet& c : term) {
    if (c == clause) {
      return true;
    }
  }
  return false;
}

// Returns true iff every clause in `subset` also appears in `superset`. Both
// must be sorted canonically by `SegmentSet::operator<`.
bool ContainsAllClauses(const CnfClauses& superset, const CnfClauses& subset) {
  if (subset.size() > superset.size()) {
    return false;
  }
  if (superset.size() <= 8) {
    for (const SegmentSet& c : subset) {
      if (!TermContainsClause(superset, c)) {
        return false;
      }
    }
    return true;
  }
  auto sup_it = superset.begin();
  auto sub_it = subset.begin();
  while (sup_it != superset.end() && sub_it != subset.end()) {
    if (*sup_it == *sub_it) {
      ++sup_it;
      ++sub_it;
    } else if (*sup_it < *sub_it) {
      ++sup_it;
    } else {
      return false;
    }
  }
  return sub_it == subset.end();
}

// Deduplicates, sorts `terms` by ascending clause count, and drops any term
// whose clause set contains an earlier smaller term (`A ⊆ B => (B -> A)`, so
// `A OR B == A`).
void SortAndFilterSubsumedTerms(std::vector<CnfClauses>& terms) {
  Deduplicate(terms);
  if (terms.size() <= 1) {
    return;
  }
  std::sort(terms.begin(), terms.end(), CnfClausesLessFast);

  std::vector<CnfClauses> kept;
  kept.reserve(terms.size());
  for (CnfClauses& term : terms) {
    bool subsumed = false;
    for (const CnfClauses& smaller : kept) {
      if (smaller.size() >= term.size()) {
        break;
      }
      if (ContainsAllClauses(term, smaller)) {
        subsumed = true;
        break;
      }
    }
    if (!subsumed) {
      kept.push_back(std::move(term));
    }
  }
  terms = std::move(kept);
}

// Folds multi-clause CNF terms sequentially from smallest clause count to
// largest so small terms widen the accumulator's disjunctive clauses early and
// absorb combinations from larger terms at each step (avoiding the isolated
// right-subtree blowup of balanced-tree folding). Assumes `!terms.empty()`.
CnfClauses FoldMultiClauseTerms(std::vector<CnfClauses> terms) {
  SortAndFilterSubsumedTerms(terms);
  CnfClauses acc = std::move(terms[0]);
  for (size_t i = 1; i < terms.size(); ++i) {
    acc = OrClauses(acc, terms[i]);
  }
  return acc;
}

void DistributeDisjunctionIntoClauses(CnfClauses& clauses,
                                      const SegmentSet& base_disjunction) {
  if (base_disjunction.empty()) {
    return;
  }
  // `clauses` comes from cofactored terms, so its clauses are already minimal
  // and disjoint from `base_disjunction`; unioning `base_disjunction` into
  // every clause preserves minimality, so Simplify() is not needed.
  for (SegmentSet& clause : clauses) {
    if (clause.size() < base_disjunction.size()) {
      SegmentSet combined = base_disjunction;
      UnionIntoDisjunction(combined, clause);
      clause = std::move(combined);
    } else {
      UnionIntoDisjunction(clause, base_disjunction);
    }
  }
  std::sort(clauses.begin(), clauses.end());
}

}  // namespace

ActivationCondition ActivationCondition::CombineOrMetadata(
    Span<const ActivationCondition* const> conditions) {
  // These fields all participate in operator==(), Hash() and operator<(), so
  // they must be combined in a commutative and associative way. Otherwise
  // folding Or() across a group of conditions would produce different results
  // depending on the order the conditions are visited in.
  const std::vector<patch_id_t>* max_activated = &conditions[0]->activated_;
  PatchEncoding max_encoding = conditions[0]->encoding_;
  for (size_t i = 1; i < conditions.size(); ++i) {
    if (conditions[i]->activated_ > *max_activated) {
      max_activated = &conditions[i]->activated_;
    }
    max_encoding = std::max(max_encoding, conditions[i]->encoding_);
  }

  ActivationCondition result;
  result.is_exclusive_ = false;
  result.activated_ = *max_activated;
  result.encoding_ = max_encoding;
  return result;
}

ActivationCondition ActivationCondition::Or(const ActivationCondition& a,
                                            const ActivationCondition& b) {
  ActivationCondition condition = CombineOrMetadata({&a, &b});
  if (a.IsAlwaysTrue() || b.IsAlwaysTrue()) {
    return condition;
  }

  condition.conditions_ = OrClauses(a.conditions_, b.conditions_);
  return condition;
}

StatusOr<ActivationCondition> ActivationCondition::OrAll(
    Span<const ActivationCondition* const> conditions) {
  TRYV(ValidateOrAllInputs(conditions));
  if (conditions.size() == 1) {
    return *conditions[0];
  }
  if (conditions.size() == 2) {
    return Or(*conditions[0], *conditions[1]);
  }

  ActivationCondition result = CombineOrMetadata(conditions);
  if (AnyConditionIsAlwaysTrue(conditions)) {
    return result;
  }

  PartitionedClauses partitioned = PartitionClauses(conditions);
  SegmentSet base_disjunction = UnionSingleClauses(partitioned.single_clauses);
  if (partitioned.multi_clauses.empty()) {
    result.conditions_.push_back(std::move(base_disjunction));
    return result;
  }

  ExtractMultiClauseIntersections(partitioned.multi_clauses, base_disjunction);

  std::vector<CnfClauses> remaining_terms =
      AbsorbAndCofactorTerms(partitioned.multi_clauses, base_disjunction);
  if (remaining_terms.empty()) {
    result.conditions_.push_back(std::move(base_disjunction));
    return result;
  }

  CnfClauses folded = FoldMultiClauseTerms(std::move(remaining_terms));
  DistributeDisjunctionIntoClauses(folded, base_disjunction);
  result.conditions_ = std::move(folded);
  return result;
}

StatusOr<ActivationCondition> ActivationCondition::OrAll(
    Span<const ActivationCondition> conditions) {
  std::vector<const ActivationCondition*> ptrs;
  ptrs.reserve(conditions.size());
  for (const ActivationCondition& c : conditions) {
    ptrs.push_back(&c);
  }
  return OrAll(ptrs);
}

bool ActivationCondition::Intersects(const common::SegmentSet& segments) const {
  for (const auto& condition_group : conditions_) {
    if (condition_group.intersects(segments)) {
      return true;
    }
  }
  return false;
}

bool ActivationCondition::IsUnchangedByMerge(
    const common::SegmentSet& merged_segments) const {
  size_t merge_size = merged_segments.size();
  if (merge_size <= 1) {
    return true;
  }
  for (const auto& condition_group : conditions_) {
    if (condition_group.intersects(merged_segments) &&
        (condition_group.size() < merge_size ||
         !merged_segments.is_subset_of(condition_group))) {
      return false;
    }
  }
  return true;
}

namespace {

struct TouchedClauseSource {
  uint32_t index;
  bool modify;
  bool has_base;
};

void MergeUntouchedAndTouchedClauses(
    absl::Span<const uint32_t> untouched_indices,
    absl::Span<const uint32_t> touched_indices,
    absl::Span<const SegmentSet> original,
    std::vector<SegmentSet>&& touched,
    std::vector<SegmentSet>& out) {
  out.clear();
  out.reserve(untouched_indices.size() + touched_indices.size());
  size_t u = 0;
  size_t t = 0;
  while (u < untouched_indices.size() && t < touched_indices.size()) {
    const SegmentSet& orig_clause = original[untouched_indices[u]];
    SegmentSet& touched_clause = touched[touched_indices[t]];
    if (orig_clause < touched_clause) {
      out.push_back(orig_clause);
      ++u;
    } else {
      out.push_back(std::move(touched_clause));
      ++t;
    }
  }
  while (u < untouched_indices.size()) {
    out.push_back(original[untouched_indices[u++]]);
  }
  while (t < touched_indices.size()) {
    out.push_back(std::move(touched[touched_indices[t++]]));
  }
}

}  // namespace

ActivationCondition ActivationCondition::ReplaceSegments(
    segment_index_t base_segment, const SegmentSet& segments) const {
  if (IsPurelyConjunctive()) {
    return ReplaceSegmentsPurelyConjunctive(base_segment, segments);
  }

  if (segments.size() == 2) {
    segment_index_t min_s = *segments.min();
    segment_index_t max_s = *segments.max();
    if (base_segment == min_s || base_segment == max_s) {
      segment_index_t other_segment = (base_segment == min_s) ? max_s : min_s;
      return ReplaceTwoSegments(base_segment, other_segment);
    }
  }

  if (segments.empty()) {
    return *this;
  }

  // Because `conditions_` is already simplified, any clause touching neither
  // `segments` nor `base_segment` cannot participate in any new subset relation
  // after replacing `segments` with `base_segment` (every touched clause
  // contains `base_segment`). Simplify only the touched clauses and merge them
  // back with the untouched clauses in sorted order.
  absl::InlinedVector<uint32_t, 32> untouched_indices;
  absl::InlinedVector<TouchedClauseSource, 32> touched_sources;
  bool has_replace = false;
  for (uint32_t i = 0; i < conditions_.size(); ++i) {
    bool hits_segments = conditions_[i].intersects(segments);
    bool has_base = conditions_[i].contains(base_segment);
    if (!hits_segments && !has_base) {
      untouched_indices.push_back(i);
    } else {
      has_replace = has_replace || hits_segments;
      touched_sources.push_back({i, hits_segments, has_base});
    }
  }
  if (!has_replace) {
    return *this;
  }

  std::vector<SegmentSet> touched;
  touched.reserve(touched_sources.size());
  for (const auto& src : touched_sources) {
    touched.push_back(conditions_[src.index]);
    if (src.modify) {
      touched.back().subtract(segments);
      touched.back().insert(base_segment);
    }
  }

  absl::InlinedVector<uint32_t, 32> sorted_touched_indices;
  SimplifyToSortedIndices(touched, /*can_have_subsets=*/true,
                          sorted_touched_indices);

  ActivationCondition new_condition;
  new_condition.activated_ = activated_;
  new_condition.is_exclusive_ = is_exclusive_;
  new_condition.encoding_ = encoding_;
  MergeUntouchedAndTouchedClauses(untouched_indices,
                                  sorted_touched_indices,
                                  conditions_,
                                  std::move(touched),
                                  new_condition.conditions_);
  return new_condition;
}

ActivationCondition ActivationCondition::ReplaceSegmentsPurelyConjunctive(
    segment_index_t base_segment, const SegmentSet& segments) const {
  // Fast path for doing replace on a purely conjunctive condition, skips
  // simplify since we can easily gaurantee the new condition is already
  // simplified.
  ActivationCondition new_condition;
  new_condition.conditions_.reserve(conditions_.size());
  bool has_replace = false;
  bool base_present = false;
  for (const auto& sub_group : conditions_) {
    if (sub_group.intersects(segments)) {
      has_replace = true;
      continue;
    }
    if (sub_group.contains(base_segment)) {
      base_present = true;
    }
    new_condition.conditions_.push_back(sub_group);
  }
  if (has_replace && !base_present) {
    SegmentSet base{base_segment};
    // Insert to keep the vector sorted.
    auto it = std::lower_bound(new_condition.conditions_.begin(),
                               new_condition.conditions_.end(), base);
    new_condition.conditions_.insert(it, std::move(base));
  }

  new_condition.activated_ = activated_;
  new_condition.is_exclusive_ =
      is_exclusive_ || new_condition.conditions_.size() == 1;
  new_condition.encoding_ = encoding_;
  return new_condition;
}

ActivationCondition ActivationCondition::ReplaceTwoSegments(
    segment_index_t base_segment, segment_index_t other_segment) const {
  absl::InlinedVector<uint32_t, 32> untouched_indices;
  absl::InlinedVector<TouchedClauseSource, 32> touched_sources;
  bool has_other_any = false;
  bool has_base_any = false;
  for (uint32_t i = 0; i < conditions_.size(); ++i) {
    bool has_other = conditions_[i].contains(other_segment);
    bool has_base = conditions_[i].contains(base_segment);
    if (!has_other && !has_base) {
      untouched_indices.push_back(i);
    } else {
      has_other_any = has_other_any || has_other;
      has_base_any = has_base_any || has_base;
      touched_sources.push_back({i, has_other, has_base});
    }
  }
  if (!has_other_any) {
    return *this;
  }

  std::vector<SegmentSet> touched;
  touched.reserve(touched_sources.size());
  for (const auto& src : touched_sources) {
    touched.push_back(conditions_[src.index]);
    if (src.modify) {
      touched.back().erase(other_segment);
      if (!src.has_base) {
        touched.back().insert(base_segment);
      }
    }
  }

  absl::InlinedVector<uint32_t, 32> sorted_touched_indices;
  // When `base_segment` did not already appear in any clause, renaming
  // `other_segment -> base_segment` is bijective and creates no subsets.
  SimplifyToSortedIndices(touched, /*can_have_subsets=*/has_base_any,
                          sorted_touched_indices);

  ActivationCondition new_condition;
  new_condition.activated_ = activated_;
  new_condition.is_exclusive_ = is_exclusive_;
  new_condition.encoding_ = encoding_;
  MergeUntouchedAndTouchedClauses(untouched_indices,
                                  sorted_touched_indices,
                                  conditions_,
                                  std::move(touched),
                                  new_condition.conditions_);
  return new_condition;
}

ActivationCondition ActivationCondition::RemoveIntersectingSubgroups(
    const SegmentSet& segments) const {
  ActivationCondition new_condition = ActivationCondition::True(0);
  new_condition.activated_ = activated_;
  new_condition.encoding_ = encoding_;

  for (const auto& condition_group : conditions_) {
    if (!condition_group.intersects(segments)) {
      new_condition.conditions_.push_back(condition_group);
    }
  }
  new_condition.is_exclusive_ =
      is_exclusive_ && !new_condition.conditions_.empty();

  // Simplify is not needed as the existing condition will already be simplified
  // and removing sub-groups does not affect simplification.
  return new_condition;
}

ActivationCondition ActivationCondition::NonCompositeSuperset() const {
  // With a mixed condition (sub group 1) AND (sub group 2) AND ...
  // we can freely drop any number of the sub groups and remain a superset
  // since AND always further restricts activation.
  //
  // Given that, we use a heuristic to pick a super set that is either all
  // conjunctive or disjunctive and roughly minimizes the activation probability
  // of the new condition.
  //
  // If the original condition has one or more sub groups with only one segment
  // then the return a conjunctive superset of just those subgroups.
  //
  // Otherwise select one subgroup to keep which has the largest min segment
  // index (since segments are ordered by decreasing probability), break ties by
  // selecting the smaller subgroup.

  if (IsPurelyConjunctive() || IsPurelyDisjunctive() || IsAlwaysTrue()) {
    return *this;
  }

  SegmentSet conjunctive;
  segment_index_t highest_s = 0;
  const SegmentSet* keep = nullptr;

  for (const auto& sub_group : conditions_) {
    if (sub_group.size() == 1) {
      conjunctive.insert(*sub_group.min());
      continue;
    }

    if (!conjunctive.empty() || sub_group.empty()) {
      continue;
    }

    segment_index_t min = *sub_group.min();
    if (!keep || min > highest_s ||
        (min == highest_s && sub_group.size() < keep->size())) {
      highest_s = min;
      keep = &sub_group;
    }
  }

  ActivationCondition out;
  out.is_exclusive_ = is_exclusive_;
  out.conditions_ = {};
  out.activated_ = activated_;
  out.encoding_ = encoding_;

  if (!conjunctive.empty()) {
    for (segment_index_t s : conjunctive) {
      out.conditions_.push_back(SegmentSet{s});
    }
    if (out.conditions_.size() == 1) {
      out.is_exclusive_ = true;
    }
    return out;
  }

  if (!keep) {
    return out;
  }

  out.conditions_ = {*keep};
  return out;
}

std::string ActivationCondition::ToString() const {
  std::stringstream out;
  out << "if (";
  bool first = true;
  for (const auto& set : conditions()) {
    if (!first) {
      out << " AND ";
    } else {
      first = false;
    }

    if (set.size() > 1) {
      out << "(";
    }
    bool first_inner = true;
    for (uint32_t id : set) {
      if (!first_inner) {
        out << " OR ";
      } else {
        first_inner = false;
      }
      out << "s" << id;
    }
    if (set.size() > 1) {
      out << ")";
    }
  }

  if (IsAlwaysTrue()) {
    out << "true";
  }

  out << ") then p" << activated();
  return out.str();
}

bool ActivationCondition::operator<(const ActivationCondition& other) const {
  if (conditions_.size() != other.conditions_.size()) {
    return conditions_.size() < other.conditions_.size();
  }

  auto a = conditions_.begin();
  auto b = other.conditions_.begin();
  while (a != conditions_.end() && b != other.conditions_.end()) {
    if (a->size() != b->size()) {
      return a->size() < b->size();
    }

    auto aa = a->begin();
    auto bb = b->begin();
    while (aa != a->end() && bb != b->end()) {
      if (*aa != *bb) {
        return *aa < *bb;
      }
      aa++;
      bb++;
    }

    a++;
    b++;
  }

  if (activated_ != other.activated_) {
    return activated_ < other.activated_;
  }

  if (is_exclusive_ != other.is_exclusive_) {
    return is_exclusive_;
  }

  return encoding_ < other.encoding_;
}

template <typename ProtoType>
ProtoType ToSetProto(const IntSet& set) {
  ProtoType values;
  for (uint32_t v : set) {
    values.add_values(v);
  }
  return values;
}

ActivationConditionProto ActivationCondition::ToConfigProto() const {
  ActivationConditionProto proto;

  for (const auto& ss : conditions()) {
    *proto.add_required_segments() = ToSetProto<SegmentsProto>(ss);
  }
  proto.set_activated_patch(activated());

  return proto;
}

StatusOr<std::vector<PatchMap::Entry>>
ActivationCondition::ActivationConditionsToPatchMapEntries(
    Span<const ActivationCondition> conditions,
    const flat_hash_map<segment_index_t, SubsetDefinition>& segments) {
  // Set whichever encoding occurs the most to be the default
  PatchEncoding default_encoding = GLYPH_KEYED;
  uint32_t max_count = 0;
  flat_hash_map<PatchEncoding, uint32_t> encoding_count;
  for (const auto& c : conditions) {
    auto& count = encoding_count[c.Encoding()];
    count++;
    if (count > max_count) {
      max_count = count;
      default_encoding = c.Encoding();
    }
  }

  std::vector<PatchMap::Entry> entries;
  if (conditions.empty()) {
    return entries;
  }

  EntryGraph graph = TRY(EntryGraph::Create(conditions, segments));
  TRYV(graph.Optimize());
  return graph.ToPatchMapEntries(default_encoding);
}

StatusOr<double> ActivationCondition::Probability(
    const SegmentProbabilityCalculator& calculator) const {
  return TRY(this->ProbabilityBound(calculator)).Value();
}

StatusOr<ProbabilityBound> ActivationCondition::ProbabilityBound(
    const SegmentProbabilityCalculator& calculator) const {
  if (conditions_.empty()) {
    return freq::ProbabilityBound(1.0, 1.0);
  }

  if (conditions_.size() == 1) {
    const auto& segment_set = conditions_[0];
    size_t size = segment_set.size();
    if (size == 0) {
      return absl::InternalError("Unexpected empty disjunctive group.");
    }
    if (size > 1) {
      return calculator.ComputeMergedProbability(segment_set);
    }
    return calculator.ComputeProbability(*segment_set.min());
  }

  return calculator.ComputeConjunctiveClauseProbability(conditions_);
}

StatusOr<double> ActivationCondition::MergedProbability(
    segment_index_t merged_segment_index, const SegmentSet& merged_segments,
    const SegmentProbabilityCalculator& calculator) const {
  return TRY(MergedProbabilityBound(merged_segment_index, merged_segments,
                                    calculator))
      .Value();
}

StatusOr<ProbabilityBound> ActivationCondition::MergedProbabilityBound(
    segment_index_t merged_segment_index, const SegmentSet& merged_segments,
    const SegmentProbabilityCalculator& calculator) const {
  if (conditions_.empty()) {
    return freq::ProbabilityBound(1.0, 1.0);
  }

  std::vector<freq::ProbabilityBound> bounds;
  bool is_conjunctive = conditions_.size() > 1;
  for (const auto& segment_set : conditions_) {
    freq::ProbabilityBound set_bound = freq::ProbabilityBound::Zero();
    size_t size = segment_set.size();
    if (size == 0) {
      return absl::InternalError("Unexpected empty disjunctive group.");
    } else if (size > 1) {
      if (segment_set.contains(merged_segment_index)) {
        SegmentSet effective = segment_set;
        effective.union_set(merged_segments);
        set_bound = calculator.ComputeMergedProbability(effective);
      } else {
        set_bound = calculator.ComputeMergedProbability(segment_set);
      }
    } else {
      segment_index_t s = *segment_set.min();
      if (s == merged_segment_index) {
        set_bound = calculator.ComputeMergedProbability(merged_segments);
      } else {
        set_bound = calculator.ComputeProbability(s);
      }
    }

    if (!is_conjunctive) {
      return set_bound;
    }
    bounds.push_back(set_bound);
  }

  return calculator.ComputeConjunctiveProbability(bounds);
}

}  // namespace ift::encoder