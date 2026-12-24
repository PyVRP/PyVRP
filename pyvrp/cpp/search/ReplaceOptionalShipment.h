#ifndef PYVRP_SEARCH_REPLACEOPTIONALSHIPMENT_H
#define PYVRP_SEARCH_REPLACEOPTIONALSHIPMENT_H

#include "LocalSearchOperator.h"

namespace pyvrp::search
{
/**
 * ReplaceOptionalShipment(data: ProblemData)
 *
 * Evaluates replacing the optional shipment :math:`V` with :math:`U`.
 */
class ReplaceOptionalShipment : public BinaryOperator
{
    using BinaryOperator::BinaryOperator;

public:
    std::pair<Cost, bool> evaluate(Route::Node *U,
                                   Route::Node *V,
                                   CostEvaluator const &costEvaluator) override;

    void apply(Route::Node *U, Route::Node *V) const override;

    std::string name() const override;

    MoveDescriptor description() const override
    {
        return {MoveDescriptor::UNPLANNED};
    }

    static bool supports(ProblemData const &data);
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_REPLACEOPTIONALSHIPMENT_H
