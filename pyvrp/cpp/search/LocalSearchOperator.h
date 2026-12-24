#ifndef PYVRP_SEARCH_LOCALSEARCHOPERATOR_H
#define PYVRP_SEARCH_LOCALSEARCHOPERATOR_H

#include "CostEvaluator.h"
#include "Measure.h"
#include "ProblemData.h"
#include "Route.h"
#include "Solution.h"  // pyvrp::search::Solution

#include <string>
#include <utility>
#include <variant>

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

// Describes which activities an operator accepts as U and how to bound
// the cost of the move, if possible.
struct MoveDescriptor
{
    enum class Source
    {
        ANY,
        PLANNED,
        UNPLANNED_CLIENT,
        UNPLANNED_PICKUP,
    };

    // Exchange consecutive visits starting at U and V. When numV is zero,
    // the block at U is inserted after V.
    struct Exchange
    {
        size_t numU;
        size_t numV;
    };

    struct Tails
    {
    };  // exchange the tails after U and V

    struct Reload
    {
    };  // insert U and a reload depot after V, in either order

    using Bound = std::variant<std::monostate, Exchange, Tails, Reload>;

    Source source = Source::ANY;
    Bound bound = {};
};

class BinaryOperator : public LocalSearchOperator<Route::Node *, Route::Node *>
{
    MoveDescriptor const description_;

protected:
    using Source = MoveDescriptor::Source;

    BinaryOperator(ProblemData const &data, MoveDescriptor description)
        : LocalSearchOperator(data), description_(description)
    {
    }

public:
    using LocalSearchOperator::LocalSearchOperator;

    // Operators opt in to filtering by describing their move at construction.
    MoveDescriptor const &description() const { return description_; }
};
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_LOCALSEARCHOPERATOR_H
