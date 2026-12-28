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
 * Rules out binary moves using the arcs that change. The remaining
 * operators are evaluated in their usual order.
 */
class BinaryMoveFilter
{
public:
    struct Visit
    {
        size_t location;
        Duration departure = 0;
        Duration twLate = std::numeric_limits<Duration>::max();
        Duration service = 0;
        Cost outgoingCost = 0;
    };

private:
    static constexpr size_t MAX_OPERATORS = 32;

    using Operators = std::span<BinaryOperator *const>;
    using Mask = std::bitset<MAX_OPERATORS>;

    // Bit positions follow the search order.
    struct Masks
    {
        // Default exchanges move up to two visits. Relocations use M = 0.
        static constexpr size_t NUM_LENGTHS = 3;

        std::array<std::array<Mask, NUM_LENGTHS>, NUM_LENGTHS> exchanges{};
        Mask tails;
        Mask reloads;
        Mask unbounded;
    };

    struct RouteData
    {
        std::vector<Visit> visits;  // empty if filtering is disabled
        Cost maxSavings;
    };

    ProblemData const &data;

    Operators operators_;
    std::vector<BinaryOperator *> candidates_;

    Masks masks_;
    std::optional<CostEvaluator> costEvaluator_;

    Solution const *solution_ = nullptr;  // null when filtering is disabled
    std::vector<RouteData> routeData_;

    Operators
    filter(Route::Node const *uNode, Route::Node const *vNode, bool reprice);

    Operators select(Mask mask);

public:
    explicit BinaryMoveFilter(ProblemData const &data) : data(data) {}

    // Borrow the solution and the ordered operators for this search.
    void init(Operators operators,
              Solution const &solution,
              CostEvaluator const &costEvaluator);

    void update(Route const &route);

    // Returns candidates in search order. vNode must be planned. The result
    // is valid until the next call.
    Operators candidates(Route::Node const *uNode, Route::Node const *vNode);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_BINARYMOVEFILTER_H
