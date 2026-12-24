#ifndef PYVRP_SEARCH_BINARYOPERATORS_H
#define PYVRP_SEARCH_BINARYOPERATORS_H

#include "CostEvaluator.h"
#include "LocalSearchOperator.h"
#include "Matrix.h"
#include "RandomNumberGenerator.h"
#include "Shipment.h"

#include <array>
#include <bitset>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace pyvrp::search
{
/**
 * Maintains the binary operators in search order. Before evaluating a pair
 * of nodes we can rule out some exchanges using only the arcs that change.
 * The remaining operators are evaluated in their usual order.
 */
class BinaryOperators
{
    using Candidates = std::span<BinaryOperator *const>;
    using Arc = std::pair<size_t, Cost>;

    static constexpr size_t MAX_OPERATORS = 32;
    static constexpr size_t MAX_EXCHANGE_SIZE = 3;
    static constexpr size_t NUM_LENGTHS = MAX_EXCHANGE_SIZE + 1;
    using Mask = std::bitset<MAX_OPERATORS>;

    // Vehicle types with the same unit costs and profile share a matrix.
    struct Table
    {
        VehicleType const &vehType;
        Matrix<Cost> costs;  // empty when computing arc costs on demand
    };

    struct RouteData
    {
        size_t tableIdx;
        std::vector<Arc> arcs;
        Cost maxSavings;  // negative disables filtering for this route
    };

    ProblemData const &data;

    std::vector<BinaryOperator *> operators_;
    std::vector<BinaryOperator *> candidates_;
    size_t maxExchangeSize_ = 0;

    // Indexed by block lengths. Bit positions follow the search order.
    std::array<std::array<Mask, NUM_LENGTHS>, NUM_LENGTHS> exchanges_{};
    Mask tails_;
    Mask reloads_;
    Mask other_;
    Mask unplannedClients_;
    Mask unplannedPickups_;

    std::vector<Shipment::Step> visits_;  // only for pricing on demand
    std::vector<Table> tables_;
    std::optional<CostEvaluator> costEvaluator_;

    // Route data is indexed by position in the current solution.
    Route const *routes_ = nullptr;
    std::vector<RouteData> routeData_;

    bool initMasks();
    void initTables();
    Cost arcCost(VehicleType const &vehType,
                 Shipment::Step const &first,
                 Shipment::Step const &second) const;
    Cost maxSavings(Route const &route) const;
    bool canReload(Route const &route,
                   Matrix<Cost> const &costs,
                   size_t uIdx,
                   Arc const *vArcs,
                   Cost savings) const;

    Mask unplanned(Route::Node const *uNode) const;
    Candidates select(Mask mask);

    template <bool Cached>
    Cost cost(Table const &table, size_t from, size_t to) const;

    template <bool Cached>
    Cost swapArcCost(Table const &uTable,
                     Table const &vTable,
                     Arc const *uArcs,
                     Arc const *vArcs) const;

    template <bool Cached>
    Candidates filter(Route::Node const *uNode, Route::Node const *vNode);

public:
    explicit BinaryOperators(ProblemData const &data);

    [[nodiscard]] bool empty() const;
    [[nodiscard]] std::vector<BinaryOperator *>::const_iterator begin() const;
    [[nodiscard]] std::vector<BinaryOperator *>::const_iterator end() const;

    // The caller retains ownership of the operators.
    void add(BinaryOperator &op);
    std::vector<BinaryOperator *> const &all() const;
    void shuffle(RandomNumberGenerator &rng);

    // Initialise after perturbation, and refresh after every route change.
    void initFilter(Solution const &solution,
                    CostEvaluator const &costEvaluator);
    void updateFilter(Route const &route);

    // Whether any operator can act on U, regardless of its neighbour.
    [[nodiscard]] bool canApply(Route::Node const *uNode) const;

    // Returns candidates in search order. vNode must be assigned. The result
    // is valid until the next call or change to the operator list.
    Candidates candidates(Route::Node const *uNode, Route::Node const *vNode);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_BINARYOPERATORS_H
