#ifndef PYVRP_SEARCH_LOCALSEARCHOPERATOR_H
#define PYVRP_SEARCH_LOCALSEARCHOPERATOR_H

#include "CostEvaluator.h"
#include "Measure.h"
#include "ProblemData.h"
#include "Route.h"
#include "Solution.h"  // pyvrp::search::Solution

#include <string>
#include <utility>

namespace pyvrp::search
{
/**
 * Simple data structure that tracks statistics about the number of times
 * an operator was evaluated and applied.
 *
 * Attributes
 * ----------
 * num_evaluations
 *     Number of evaluated moves.
 * num_applications
 *     Number of applied, improving moves.
 */
struct OperatorStatistics
{
    size_t numEvaluations = 0;
    size_t numApplications = 0;
};

template <std::same_as<Route::Node *>... Args> class LocalSearchOperator
{
protected:
    ProblemData const &data;
    mutable OperatorStatistics stats_;

public:
    /**
     * Determines the cost delta of applying this move to the arguments. If the
     * cost delta is negative, this is an improving move. The second, boolean
     * return value indicates whether the operator believes the move should be
     * applied (i.e., improves the solution).
     *
     * Moves that the operator believes should be applied must be fully
     * evaluated. The operator, however, is free to return early if it knows
     * the move will never be good: that is, when it determines the cost delta
     * cannot become negative at all. In that case, the returned (non-negative)
     * cost delta may not be a complete evaluation.
     */
    virtual std::pair<Cost, bool> evaluate(Args... args,
                                           CostEvaluator const &costEvaluator)
        = 0;

    /**
     * Applies this move to the given arguments. Should only be called
     * when ``evaluate()`` suggests applying the move.
     */
    virtual void apply(Args... args) const = 0;

    /**
     * Called once after loading the solution to improve. This can be used to
     * e.g. update local operator state.
     */
    virtual void init([[maybe_unused]] Solution &solution)
    {
        stats_ = {};  // reset call statistics
    };

    /**
     * Operator name.
     */
    virtual std::string name() const = 0;

    /**
     * Returns evaluation and application statistics collected since the last
     * solution initialisation.
     */
    OperatorStatistics const &statistics() const { return stats_; }

    /**
     * Determines whether this operator can find improving moves for the given
     * data instance.
     */
    static bool supports([[maybe_unused]] ProblemData const &data);

    /**
     * Called when a route has been changed.
     */
    virtual void update([[maybe_unused]] Route const *route) {};

    LocalSearchOperator(ProblemData const &data) : data(data){};
    virtual ~LocalSearchOperator() = default;
};

using UnaryOperator = LocalSearchOperator<Route::Node *>;

class BinaryOperator : public LocalSearchOperator<Route::Node *, Route::Node *>
{
public:
    using LocalSearchOperator::LocalSearchOperator;

    struct MoveDescriptor
    {
        enum
        {
            EXCHANGE,  // (N, M)-exchange, including swap and relocate
            TAILS,     // exchange the tails after U and V
            RELOAD,    // insert U and a reload depot after V, in either order
            OTHER,
        } type;

        size_t N = 0;  // fields are used to describe (N, M)-exchange moves
        size_t M = 0;
    };

    // Describes how the operator changes the routes at U and V.
    virtual MoveDescriptor description() const
    {
        return {MoveDescriptor::OTHER};
    }
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_LOCALSEARCHOPERATOR_H
