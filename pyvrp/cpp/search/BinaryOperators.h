#ifndef PYVRP_SEARCH_BINARYOPERATORS_H
#define PYVRP_SEARCH_BINARYOPERATORS_H

#include "CostEvaluator.h"
#include "LocalSearchOperator.h"
#include "RandomNumberGenerator.h"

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
 * Maintains the binary operators in search order. Before evaluating a pair
 * of nodes we can rule out some moves using only the arcs that change.
 * The remaining operators are evaluated in their usual order.
 */
class BinaryOperators
{
    using Operators = std::vector<BinaryOperator *>;
    using Candidates = std::span<BinaryOperator *const>;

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
    Operators candidates_;

    Masks masks_;
    std::optional<CostEvaluator> costEvaluator_;

    // Route data is indexed by position in the current solution.
    Route const *routes_ = nullptr;
    std::vector<RouteData> routeData_;

    Candidates select(Mask mask);

public:
    explicit BinaryOperators(ProblemData const &data) : data(data) {}

    [[nodiscard]] bool empty() const { return operators_.empty(); }
    [[nodiscard]] auto begin() const { return operators_.begin(); }
    [[nodiscard]] auto end() const { return operators_.end(); }
    [[nodiscard]] Operators const &all() const { return operators_; }

    // The caller retains ownership of the operators.
    void add(BinaryOperator &op);
    void shuffle(RandomNumberGenerator &rng);

    // Initialise after perturbation, and refresh after every route change.
    void initFilter(Solution const &solution,
                    CostEvaluator const &costEvaluator);
    void updateFilter(Route const &route);

    // Whether any operator can act on U, regardless of its neighbour.
    [[nodiscard]] bool canApply(Route::Node const *uNode) const;

    // Returns candidates in search order. vNode must be planned. The result
    // is valid until the next call or change to the operator list.
    Candidates candidates(Route::Node const *uNode, Route::Node const *vNode);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_BINARYOPERATORS_H
