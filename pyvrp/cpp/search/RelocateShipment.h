#ifndef PYVRP_SEARCH_RELOCATESHIPMENT_H
#define PYVRP_SEARCH_RELOCATESHIPMENT_H

#include "DynamicBitset.h"
#include "LocalSearchOperator.h"

#include <vector>

namespace pyvrp::search
{
/**
 * RelocateShipment(data: ProblemData)
 *
 * Evaluates relocating the shipment :math:`U` after :math:`V` in different
 * routes. The operator skips this pickup position if removing the shipment
 * and inserting only its pickup increases penalised cost. This check keeps
 * the target route's current load penalty. For each retained pickup, the
 * operator tries delivery positions in order until it finds an improving move.
 */
class RelocateShipment : public BinaryOperator
{
    struct Move
    {
        size_t pos = 0;
    };

    Move move_;

    DynamicBitset hasCachedRemoveCost_;
    std::vector<Cost> removeCost_;

public:
    std::pair<Cost, bool> evaluate(Route::Node *U,
                                   Route::Node *V,
                                   CostEvaluator const &costEvaluator) override;

    void apply(Route::Node *U, Route::Node *V) const override;

    void init(Solution &solution) override;

    std::string name() const override;

    static bool supports(ProblemData const &data);

    void update(Route const *route) override;

    RelocateShipment(ProblemData const &data);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_RELOCATESHIPMENT_H
