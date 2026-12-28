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

// Departure plus travel time must fit in a Duration.
Duration const MAX_DURATION
    = std::numeric_limits<Duration>::max() / Duration(2);

struct Costs
{
    ProblemData const &data;
    Route const &route;
    Cost timeWarpPenalty = 0;

    Matrix<Distance> const &distances = data.distanceMatrix(route.profile());
    Matrix<Duration> const &durations = data.durationMatrix(route.profile());
    bool useDuration = route.unitDurationCost() != 0 || timeWarpPenalty != 0;

    Cost operator()(Visit const &from, Visit const &to) const;
    Cost distanceCost(Visit const &from, Visit const &to) const;
    Cost totalCost(Visit const &from, Visit const &to) const;

    // Change in cost when the arc points to a different visit or is
    // travelled by a different vehicle.
    Cost delta(Visit const &from, Visit const &to) const;
};

Cost Costs::operator()(Visit const &from, Visit const &to) const
{
    if (!useDuration)
        return distanceCost(from, to);

    return totalCost(from, to);
}

Cost Costs::distanceCost(Visit const &from, Visit const &to) const
{
    auto const distance = distances(from.location, to.location);
    return route.unitDistanceCost() * static_cast<Cost>(distance);
}

Cost Costs::totalCost(Visit const &from, Visit const &to) const
{
    Cost cost = 0;
    if (route.unitDistanceCost() != 0)
        cost = distanceCost(from, to);

    auto const duration = durations(from.location, to.location);
    cost += route.unitDurationCost()
            * (static_cast<Cost>(duration) + static_cast<Cost>(from.service));
    auto const arrival = from.departure + std::min(duration, MAX_DURATION);
    if (arrival > to.twLate)
        cost += timeWarpPenalty * static_cast<Cost>(arrival - to.twLate);

    return cost;
}

Cost Costs::delta(Visit const &from, Visit const &to) const
{
    return (*this)(from, to) - from.outgoingCost;
}
}  // namespace

BinaryMoveFilter::Operators BinaryMoveFilter::filter(Route::Node const *uNode,
                                                     Route::Node const *vNode,
                                                     bool reprice)
{
    auto const *uRoute = uNode->route();
    auto const *vRoute = vNode->route();
    auto const *routes = solution_->routes.data();
    auto const &uData = routeData_[std::distance(routes, uRoute)];
    auto const &vData = routeData_[std::distance(routes, vRoute)];
    if (uData.visits.empty() || vData.visits.empty())
        return operators_;

    // With only a common distance rate, the bound needs no durations.
    auto const distanceOnly = !reprice && uRoute->unitDurationCost() == 0
                              && uRoute->unitDistanceCost() != 0;
    auto const timeWarpPenalty = distanceOnly || !data.hasTimeWindows()
                                     ? 0
                                     : costEvaluator_->twPenalty(1);
    Costs const uCosts{data, *uRoute, timeWarpPenalty};
    Costs const vCosts{data, *vRoute, timeWarpPenalty};

    auto const *uVisits = &uData.visits[uNode->pos()];
    auto const *vVisits = &vData.visits[vNode->pos()];
    auto const savings
        = uData.maxSavings + (uRoute == vRoute ? 0 : vData.maxSavings);
    auto const numUVisits = uRoute->numClients() + 2 * uRoute->numShipments();

    auto const swapArcCost = [&](Visit const *first, Visit const *second)
    {
        return uCosts.delta(first[0], second[1])
               + vCosts.delta(second[0], first[1]);
    };

    auto mask = masks_.unbounded;

    // Operators already check for overlap. Here we only need the
    // route boundaries and the start depot as an insertion point.
    auto const maxU = uRoute->size() - uNode->pos() - 1;
    auto const maxV
        = vNode->isStartDepot() ? 0 : vRoute->size() - vNode->pos() - 1;

    // Incoming arcs are shared across all block lengths.
    auto const insertCost = vCosts.delta(vVisits[0], uVisits[0]);
    auto const swapInCost = maxV ? swapArcCost(uVisits - 1, vVisits - 1) : 0;

    // Extending either block transfers one more internal arc. Accumulate
    // the change in price as we go.
    Cost uDelta = 0;
    for (size_t numU = 1; numU <= std::min(maxU, Masks::NUM_LENGTHS - 1);
         ++numU)
    {
        auto const &uLast = uVisits[numU - 1];
        if (reprice && numU > 1)
            uDelta += vCosts.delta(uVisits[numU - 2], uLast);

        // Closing the gap may also save the vehicle's fixed cost.
        auto const gap = uCosts.delta(uVisits[-1], uVisits[numU]);
        auto const insert = vCosts.delta(uLast, vVisits[1]);
        auto const deltaCost = insertCost + gap + insert + uDelta;
        if (numU == numUVisits || deltaCost < savings)
            mask |= masks_.exchanges[numU][0];

        Cost vDelta = 0;
        for (size_t numV = 1; numV <= std::min(maxV, numU); ++numV)
        {
            auto const &vLast = vVisits[numV - 1];
            if (reprice && numV > 1)
                vDelta += uCosts.delta(vVisits[numV - 2], vLast);

            // The last visits now travel on the opposite vehicles.
            auto const swapOutCost = swapArcCost(&vLast, &uLast);
            if (swapInCost + swapOutCost + (uDelta + vDelta) < savings)
                mask |= masks_.exchanges[numU][numV];
        }
    }

    if (masks_.tails.any() && uRoute != vRoute
        && uNode->trip() + 1 == uRoute->numTrips()
        && vNode->trip() + 1 == vRoute->numTrips())
    {
        // The cut arcs suffice when the tails keep their price and both
        // routes stay in use with the same end depot.
        if (reprice || uRoute->endDepot() != vRoute->endDepot()
            || (vNode->isStartDepot() && n(uNode)->isEndDepot())
            || swapArcCost(uVisits, vVisits) < savings)
            mask |= masks_.tails;
    }

    // Removing the only visit may also save the vehicle's fixed cost.
    if (numUVisits == 1)
        mask |= masks_.reloads;
    else if (masks_.reloads.any() && vRoute->numTrips() < vRoute->maxTrips())
    {
        // Close the gap at U and try each reload depot before and after U.
        auto const &uVisit = uVisits[0];
        auto const &from = vVisits[0];
        auto const &to = vVisits[1];
        auto const gap = uCosts.delta(uVisits[-1], uVisits[1]);
        auto const limit
            = savings + from.outgoingCost + uVisit.outgoingCost - gap;
        auto const &vehType = data.vehicleType(vRoute->vehicleType());
        for (auto const depot : vehType.reloadDepots)
        {
            Visit const reload{data.depot(depot).location};
            auto const before = vCosts(from, reload) + vCosts(reload, uVisit);
            auto const after = vCosts(from, uVisit) + vCosts(uVisit, reload);
            if (before + vCosts(uVisit, to) < limit
                || after + vCosts(reload, to) < limit)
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
    // Take the lowest set bit first to preserve the search order.
    size_t count = 0;
    for (auto bits = mask.to_ulong(); bits; bits &= bits - 1)
        candidates_[count++] = operators_[std::countr_zero(bits)];

    return {candidates_.data(), count};
}

void BinaryMoveFilter::init(Operators operators,
                            Solution const &solution,
                            CostEvaluator const &costEvaluator)
{
    operators_ = operators;
    solution_ = nullptr;
    if (operators_.size() < 2 || operators_.size() > MAX_OPERATORS)
        return;

    masks_ = {};
    for (size_t idx = 0; idx != operators_.size(); ++idx)
    {
        auto const [type, N, M] = operators_[idx]->description();
        switch (type)
        {
        case BinaryOperator::MoveDescriptor::EXCHANGE:
            if (!N || M > N)
                return;

            if (N < masks_.exchanges.size())
                masks_.exchanges[N][M].set(idx);
            else
                masks_.unbounded.set(idx);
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

    // Shipment-only instances need just the split check. For the arc
    // bounds we also need non-negative distances and durations.
    if (!costEvaluator_ && data.numClients()
        && std::ranges::min(data.distanceMatrices() | std::views::join) >= 0
        && std::ranges::min(data.durationMatrices() | std::views::join) >= 0)
        routeData_.resize(data.numVehicles());

    costEvaluator_ = costEvaluator;
    if (data.numClients() && routeData_.empty())
        return;

    solution_ = &solution;
    for (auto const &route : solution.routes)
        update(route);
}

void BinaryMoveFilter::update(Route const &route)
{
    if (!solution_ || routeData_.empty())
        return;

    auto const idx = std::distance(solution_->routes.data(), &route);
    auto &info = routeData_[idx];

    // Empty routes cost zero even when the depot-to-depot arc is expensive.
    // Negative fixed costs can also offset large travel costs. In both
    // cases, cancellation in the bound can hide an improving move.
    if (route.empty() || route.fixedVehicleCost() < 0)
    {
        info.visits.clear();
        return;
    }

    // Only charge time warp on proposed arcs. All existing time warp
    // is included in the potential savings below.
    Costs const prices{data, route};
    Duration duration = 0;
    info.visits.resize(route.size());
    info.visits.back() = {data.depot(route.endDepot()).location};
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
            = std::min(early, MAX_DURATION - service) + service;
        auto &from = info.visits[pos - 1];
        auto const &to = info.visits[pos];
        from = {at.front().location(), departure, timing.startLate(), service};
        from.outgoingCost = prices(from, to);
        if (route.unitDurationCost() != 0)
            duration += service + prices.durations(from.location, to.location);
    }

    // At best we save all waiting time, overtime and penalties.
    auto const cost = costEvaluator_->penalisedCost(route);
    auto const base = route.unitDurationCost() * static_cast<Cost>(duration);
    info.maxSavings
        = cost - (route.distanceCost() + base + route.fixedVehicleCost());
}

BinaryMoveFilter::Operators
BinaryMoveFilter::candidates(Route::Node const *uNode, Route::Node const *vNode)
{
    assert(uNode->isClient() || uNode->isPickup());
    assert(vNode->route());

    if (!solution_)
        return operators_;

    auto const *uRoute = uNode->route();
    auto const *vRoute = vNode->route();

    // All moves we can bound require a planned U.
    if (!uRoute)
        return select(masks_.unbounded);

    // A block cannot move between trips of the same route. Immediately
    // after its predecessor, a relocation does nothing and a swap has no gap.
    if (uRoute == vRoute
        && (uNode->pos() == vNode->pos() + 1 || uNode->trip() != vNode->trip()))
        return select(masks_.unbounded);

    if (uRoute->numShipments())
    {
        // A block cannot move separately from a shipment already on board.
        auto const before = uNode->pos() - 1;
        if (uRoute->numPickups(before) != uRoute->numDeliveries(before))
            return select(masks_.unbounded | masks_.reloads);

        if (uNode->isPickup())
            return operators_;
    }

    auto const reprice
        = uRoute->profile() != vRoute->profile()
          || uRoute->unitDistanceCost() != vRoute->unitDistanceCost()
          || uRoute->unitDurationCost() != vRoute->unitDurationCost();

    return filter(uNode, vNode, reprice);
}
