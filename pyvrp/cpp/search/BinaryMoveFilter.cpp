#include "BinaryMoveFilter.h"
#include "Matrix.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <iterator>
#include <limits>
#include <ranges>

using pyvrp::Cost;
using pyvrp::Distance;
using pyvrp::Duration;
using pyvrp::Matrix;
using pyvrp::ProblemData;
using pyvrp::search::BinaryMoveFilter;
using pyvrp::search::Route;

namespace
{
using Visit = BinaryMoveFilter::Visit;

// Computes a lower bound on the arc cost for the route's vehicle.
struct Costs
{
    ProblemData const &data;
    Route const &route;
    Cost timeWarpPenalty = 0;

    Matrix<Distance> const &distances = data.distanceMatrix(route.profile());
    Matrix<Duration> const &durations = data.durationMatrix(route.profile());
    bool useDuration = route.unitDurationCost() != 0 || timeWarpPenalty != 0;

    // Distance, travel, service, and unavoidable time warp of ``from -> to``.
    Cost operator()(Visit const &from, Visit const &to) const;

    // Cost minus ``from``'s outgoing cost.
    Cost delta(Visit const &from, Visit const &to) const;
};

Cost Costs::operator()(Visit const &from, Visit const &to) const
{
    Cost cost = 0;
    if (route.unitDistanceCost() != 0)
    {
        auto const distance = distances(from.location, to.location);
        cost = route.unitDistanceCost() * static_cast<Cost>(distance);
    }

    if (!useDuration)
        return cost;

    auto const duration = durations(from.location, to.location);
    cost += route.unitDurationCost()
            * (static_cast<Cost>(duration) + static_cast<Cost>(from.service));

    auto const arrival  // departure + duration must not overflow
        = std::min(from.departure,
                   std::numeric_limits<Duration>::max() - duration)
          + duration;

    if (arrival > to.twLate)  // unavoidable time warp
        cost += timeWarpPenalty * static_cast<Cost>(arrival - to.twLate);

    return cost;
}

Cost Costs::delta(Visit const &from, Visit const &to) const
{
    return (*this)(from, to) - from.outgoingCost;
}
}  // namespace

bool BinaryMoveFilter::RouteBounds::hasBounds() const
{
    return !visits.empty();
}

BinaryMoveFilter::Operators BinaryMoveFilter::filter(Route::Node const *U,
                                                     Route::Node const *V)
{
    auto const *uRoute = U->route();
    auto const *vRoute = V->route();

    auto const *routes = solution_->routes.data();
    auto const &uBounds = bounds_[std::distance(routes, uRoute)];
    auto const &vBounds = bounds_[std::distance(routes, vRoute)];

    if (!uBounds.hasBounds() || !vBounds.hasBounds())
        return operators_;

    // Can we reuse the cached costs of arcs that change vehicles?
    auto const useCache
        = uRoute->profile() == vRoute->profile()
          && uRoute->unitDistanceCost() == vRoute->unitDistanceCost()
          && uRoute->unitDurationCost() == vRoute->unitDurationCost();

    // With only a common distance rate, the bound needs no durations.
    auto const distanceOnly = useCache && uRoute->unitDurationCost() == 0
                              && uRoute->unitDistanceCost() != 0;

    // And this only matters if there's a meaningful duration component.
    auto const timeWarpPenalty = distanceOnly || !data.hasTimeWindows()
                                     ? 0
                                     : costEvaluator_->twPenalty(1);

    Costs const uCosts{data, *uRoute, timeWarpPenalty};
    Costs const vCosts{data, *vRoute, timeWarpPenalty};

    auto const *uVisits = &uBounds.visits[U->pos()];
    auto const *vVisits = &vBounds.visits[V->pos()];

    auto const maxSavings = uRoute == vRoute          // maximum possible
                                ? uBounds.maxSavings  // savings on both routes
                                : uBounds.maxSavings + vBounds.maxSavings;

    // Complete operator mask. We will populate this with the various filtered
    // operators below, in order. The unbounded operators are always returned.
    auto mask = masks_.unbounded;

    // Exchanges up to N, M < 3.
    // Count from U or V up to the end depot. A start depot can only serve as
    // an insertion point for a relocation.
    auto const uTailLength = uRoute->size() - U->pos() - 1;
    auto const vTailLength
        = V->isStartDepot() ? 0 : vRoute->size() - V->pos() - 1;

    // Number of client and shipment visits on U's route.
    auto const uSize = uRoute->numClients() + 2 * uRoute->numShipments();

    // Relocate links V to U. Swap links each predecessor to the other
    // block's first visit. These incoming arcs are independent of N and M.
    auto const relocateIn = vCosts.delta(vVisits[0], uVisits[0]);
    auto const exchangeIn = vTailLength != 0
                                ? uCosts.delta(uVisits[-1], vVisits[0])
                                      + vCosts.delta(vVisits[-1], uVisits[0])
                                : 0;

    // Both moves transfer U's block to V's vehicle. Each extension adds
    // one internal arc whose cost may change.
    Cost uDelta = 0;
    for (size_t N = 1; N <= uTailLength && N < masks_.exchanges.size(); ++N)
    {
        auto const &uLast = uVisits[N - 1];
        if (!useCache && N > 1)
            uDelta += vCosts.delta(uVisits[N - 2], uLast);

        // Relocate the N visits starting at U to just after V. Emptying
        // U's route may also save the vehicle's fixed cost.
        auto const gap = uCosts.delta(uVisits[-1], uVisits[N]);
        auto const relocateOut = vCosts.delta(uLast, vVisits[1]);
        auto const relocateDelta = relocateIn + gap + relocateOut + uDelta;
        if (N == uSize || relocateDelta < maxSavings)
            mask |= masks_.exchanges[N][0];

        // Swap the N visits starting at U with M visits starting at V.
        Cost vDelta = 0;
        for (size_t M = 1; M <= std::min(vTailLength, N); ++M)
        {
            auto const &vLast = vVisits[M - 1];
            if (!useCache && M > 1)
                vDelta += uCosts.delta(vVisits[M - 2], vLast);

            // Connect each block's last visit to the other block's successor.
            auto const exchangeOut = uCosts.delta(vLast, uVisits[N])
                                     + vCosts.delta(uLast, vVisits[M]);
            auto const exchangeDelta
                = exchangeIn + exchangeOut + (uDelta + vDelta);
            if (exchangeDelta < maxSavings)
                mask |= masks_.exchanges[N][M];
        }
    }

    // Tails. Both routes are non-empty, tail swaps are symmetric, so we need
    // to consider each pair of tails only once.
    if (masks_.tails.any() && uRoute < vRoute
        && U->trip() + 1 == uRoute->numTrips()
        && V->trip() + 1 == vRoute->numTrips())
    {
        // We can bound the swap using just the arcs leaving U and V if
        // both vehicles share the same routing profile, unit costs and
        // end depot, and both routes remain in use.
        auto const sameEnd = uRoute->endDepot() == vRoute->endDepot();
        auto const emptiesV = V->isStartDepot() && n(U)->isEndDepot();
        if (!useCache || !sameEnd || emptiesV
            || uCosts.delta(uVisits[0], vVisits[1])
                       + vCosts.delta(vVisits[0], uVisits[1])
                   < maxSavings)
            mask |= masks_.tails;
    }

    // Reloads. Only when V's route can do more trips.
    if (masks_.reloads.any() && vRoute->numTrips() < vRoute->maxTrips())
    {
        auto const &uVisit = uVisits[0];  // U
        auto const &from = vVisits[0];    // V
        auto const &to = vVisits[1];      // n(V)

        auto const remove = uCosts.delta(uVisits[-1], uVisits[1]);
        auto const relocateOut = vCosts.delta(uVisit, to);  // U -> n(V)

        auto const &vehType = data.vehicleType(vRoute->vehicleType());
        for (auto const depot : vehType.reloadDepots)
        {
            Visit const reload{data.depot(depot).location};
            auto const before = vCosts.delta(from, reload)  // depot before U
                                + vCosts(reload, uVisit) + relocateOut;

            auto const after = relocateIn + vCosts.delta(uVisit, reload)
                               + vCosts(reload, to);  // depot after U

            // Removing U's only visit may save the vehicle's fixed cost.
            // Otherwise the move must potentially be improving.
            if (uSize == 1 || remove + before < maxSavings
                || remove + after < maxSavings)
            {
                mask |= masks_.reloads;
                break;
            }
        }
    }

    return select(mask);
}

BinaryMoveFilter::Operators BinaryMoveFilter::select(Mask mask)
{
    // While there are set bits, take the lowest bit's operator to preserve
    // search order, and clear it.
    size_t count = 0;
    for (auto bits = mask.to_ulong(); bits != 0; bits &= bits - 1)
        candidates_[count++] = operators_[std::countr_zero(bits)];

    return {candidates_.data(), count};
}

BinaryMoveFilter::BinaryMoveFilter(ProblemData const &data) : data(data) {}

void BinaryMoveFilter::init(Operators operators,
                            Solution const &solution,
                            CostEvaluator const &costEvaluator)
{
    operators_ = operators;
    solution_ = nullptr;

    if (operators_.size() > MAX_OPERATORS)  // too many operators for the
        return;                             // filter to handle

    masks_ = {};
    for (size_t idx = 0; idx != operators_.size(); ++idx)
    {
        auto const [type, N, M] = operators_[idx]->description();
        switch (type)
        {
        case BinaryOperator::MoveDescriptor::EXCHANGE:
            if (N == 0 || M > N)
                return;

            if (N < masks_.exchanges.size())      // filter supports this
                masks_.exchanges[N][M].set(idx);  // exchange move
            else
                masks_.unbounded.set(idx);  // too big
            break;

        case BinaryOperator::MoveDescriptor::TAILS:
            masks_.tails.set(idx);
            break;

        case BinaryOperator::MoveDescriptor::RELOAD:
            masks_.reloads.set(idx);
            break;

        case BinaryOperator::MoveDescriptor::OTHER:
            masks_.unbounded.set(idx);
            break;
        }
    }

    candidates_.resize(operators_.size());

    // Only client moves use the arc cost bounds. These assume non-negative
    // distances and durations, which we check once on initialisation.
    if (!costEvaluator_ && data.numClients() != 0
        && std::ranges::min(data.distanceMatrices() | std::views::join) >= 0
        && std::ranges::min(data.durationMatrices() | std::views::join) >= 0)
        bounds_.resize(data.numVehicles());

    costEvaluator_ = costEvaluator;
    if (data.numClients() != 0 && bounds_.empty())
        return;

    solution_ = &solution;
    for (auto const &route : solution.routes)
        update(route);
}

void BinaryMoveFilter::update(Route const &route)
{
    if (!solution_ || bounds_.empty())
        return;

    auto const idx = std::distance(solution_->routes.data(), &route);
    auto &bounds = bounds_[idx];

    // Empty routes cost zero even when the depot-to-depot arc is expensive.
    // Negative fixed costs can also offset large travel costs. In both
    // cases, cancellation in the bound can hide an improving move.
    if (route.empty() || route.fixedVehicleCost() < 0)
    {
        bounds.visits.clear();
        return;
    }

    // Only charge time warp on proposed arcs. All existing time warp
    // is included in the potential savings below.
    Costs const prices{data, route};
    Duration duration = 0;
    auto const &end = data.depot(route.endDepot());
    bounds.visits.resize(route.size());
    bounds.visits.back() = {end.location, 0, end.twLate};
    for (size_t pos = route.size() - 1; pos > 0; --pos)
    {
        auto const *node = route[pos - 1];
        auto const at = route.at(pos - 1);
        auto const timing = at.duration(route.profile());
        auto const service = timing.duration();

        // Use the client's own opening time. startEarly() also accounts
        // for its release time at the depot.
        auto const early = node->isClient() ? data.client(node->idx()).twEarly
                                            : timing.startEarly();
        auto const departure
            = std::min(early, std::numeric_limits<Duration>::max() - service)
              + service;
        auto &from = bounds.visits[pos - 1];
        auto const &to = bounds.visits[pos];
        from = {at.front().location(), departure, timing.startLate(), service};
        from.outgoingCost = prices(from, to);
        if (route.unitDurationCost() != 0)
            duration += service + prices.durations(from.location, to.location);
    }

    // At best we save all waiting time, overtime and penalties.
    auto const cost = costEvaluator_->penalisedCost(route);
    auto const base = route.unitDurationCost() * static_cast<Cost>(duration);
    bounds.maxSavings
        = cost - (route.distanceCost() + base + route.fixedVehicleCost());
}

BinaryMoveFilter::Operators BinaryMoveFilter::candidates(Route::Node const *U,
                                                         Route::Node const *V)
{
    assert(U->isClient() || U->isPickup());
    assert(V->route());

    if (!solution_)
        return operators_;

    auto const *uRoute = U->route();
    auto const *vRoute = V->route();

    if (!uRoute)  // all moves we can bound require a planned U.
        return select(masks_.unbounded);

    // All bounded moves within a route must stay on the same trip, so we only
    // have to evaluate the unbounded moves.
    if (uRoute == vRoute && U->trip() != V->trip())
        return select(masks_.unbounded);

    if (uRoute->numShipments())
    {
        // A move must not break up a shipment pair, so filter out operators
        // that will break a shipment pair.
        auto const before = U->pos() - 1;
        if (uRoute->numPickups(before) != uRoute->numDeliveries(before))
            return select(masks_.unbounded | masks_.reloads);

        if (U->isPickup())
            return operators_;
    }

    return filter(U, V);
}
