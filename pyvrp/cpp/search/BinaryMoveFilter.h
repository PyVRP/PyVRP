#ifndef PYVRP_SEARCH_BINARYMOVEFILTER_H
#define PYVRP_SEARCH_BINARYMOVEFILTER_H

#include "CostEvaluator.h"
#include "LocalSearchOperator.h"

#include <array>
#include <bitset>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace pyvrp::search
{
/**
 * Filter that quickly rules out binary operator moves that will never be able
 * to improve (U, V) pairs. Only the non-rejected operators are returned as
 * candidates.
 */
class BinaryMoveFilter
{
public:
    struct Visit  // cached bounding information
    {
        size_t location;
        Duration departure = 0;  // earliest possible departure
        Duration twLate = std::numeric_limits<Duration>::max();
        Duration service = 0;
        Cost outgoingCost = 0;  // cost to current successor
    };

private:
    static constexpr size_t MAX_OPERATORS = 32;

    using Operators = std::span<BinaryOperator *const>;
    using Mask = std::bitset<MAX_OPERATORS>;

    struct OperatorMasks
    {
        // Default exchanges move up to two visits. Relocations use M = 0.
        static constexpr size_t NUM_LENGTHS = 3;
        std::array<std::array<Mask, NUM_LENGTHS>, NUM_LENGTHS> exchanges;

        Mask tails;
        Mask reloads;
        Mask unbounded;
    };

    struct RouteBounds
    {
        std::vector<Visit> visits;  // per route node
        Cost maxSavings;            // of removing all waiting and violations

        bool hasBounds() const;  // is filtering possible for this route?
    };

    ProblemData const &data;

    Operators operators_;
    std::vector<BinaryOperator *> candidates_;

    OperatorMasks masks_;
    std::optional<CostEvaluator> costEvaluator_;

    Solution const *solution_ = nullptr;  // null when filtering is disabled
    std::vector<RouteBounds> bounds_;

    // Rules out non-improving operators for (U, V).
    Operators filter(Route::Node const *U, Route::Node const *V);

    // Returns the operators whose bits are set in the given mask.
    Operators select(Mask mask);

public:
    explicit BinaryMoveFilter(ProblemData const &data);

    // Borrow the solution and the ordered operators for this search.
    void init(Operators operators,
              Solution const &solution,
              CostEvaluator const &costEvaluator);

    // Update the tracked cost statistics for the updated route.
    void update(Route const &route);

    // Returns candidate operators in search order.
    Operators candidates(Route::Node const *U, Route::Node const *V);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_BINARYMOVEFILTER_H
