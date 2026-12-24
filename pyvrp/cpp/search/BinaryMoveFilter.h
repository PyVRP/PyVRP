#ifndef PYVRP_SEARCH_BINARYMOVEFILTER_H
#define PYVRP_SEARCH_BINARYMOVEFILTER_H

#include "CostEvaluator.h"
#include "LocalSearchOperator.h"

#include <array>
#include <bitset>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace pyvrp::search
{
/**
 * Rules out binary moves using the arcs that change. The remaining
 * operators are evaluated in their usual order.
 */
class BinaryMoveFilter
{
    using Operators = std::span<BinaryOperator *const>;

    // Departure plus travel time must fit in a Duration.
    static inline Duration const MAX_DURATION
        = std::numeric_limits<Duration>::max() / Duration(2);
    static constexpr size_t MAX_OPERATORS = 32;
    static constexpr size_t MAX_EXCHANGE_SIZE = 3;
    static constexpr size_t NUM_LENGTHS = MAX_EXCHANGE_SIZE + 1;
    using Mask = std::bitset<MAX_OPERATORS>;

    struct Visit
    {
        size_t location;
        Duration departure = 0;
        Duration twLate = std::numeric_limits<Duration>::max();
        Duration service = 0;
    };

    using Arc = std::pair<Visit, Cost>;

    struct RouteData
    {
        std::vector<Arc> arcs;  // empty if filtering is disabled
        Cost maxSavings;
    };

    template <bool distanceOnly> struct Costs;
    template <bool distanceOnly> struct NodePair;

    // Bit positions follow the search order.
    struct Masks
    {
        size_t maxSize = 0;
        std::array<std::array<Mask, NUM_LENGTHS>, NUM_LENGTHS> exchanges{};
        Mask tails;
        Mask reloads;
        Mask unbounded;
        Mask unplanned;
    };

    ProblemData const &data;

    Operators operators_;
    std::vector<BinaryOperator *> candidates_;

    Masks masks_;
    std::optional<CostEvaluator> costEvaluator_;

    // Route data is indexed by position in the current solution.
    Route const *routes_ = nullptr;
    std::vector<RouteData> routeData_;

    Operators select(Mask mask);

public:
    explicit BinaryMoveFilter(ProblemData const &data) : data(data) {}

    // Borrow the operators in search order for the duration of this search.
    void init(Operators operators,
              Solution const &solution,
              CostEvaluator const &costEvaluator);
    void update(Route const &route);

    // Whether any operator can act on U, regardless of its neighbour.
    [[nodiscard]] bool canApply(Route::Node const *uNode) const;

    // Returns candidates in search order. vNode must be planned. The result
    // is valid until the next call.
    Operators candidates(Route::Node const *uNode, Route::Node const *vNode);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_BINARYMOVEFILTER_H
