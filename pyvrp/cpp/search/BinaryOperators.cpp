#include "BinaryOperators.h"
#include "Matrix.h"
#include "constants.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <limits>
#include <ranges>
#include <variant>

using pyvrp::Cost;
using pyvrp::Duration;
using pyvrp::ProblemData;
using pyvrp::search::BinaryOperator;
using pyvrp::search::BinaryOperators;
using pyvrp::search::Route;

namespace
{
auto const MAX_DURATION = std::numeric_limits<Duration>::max() / Duration(2);
}  // namespace

template <bool distanceOnly> struct BinaryOperators::Costs
{
    ProblemData const &data;
    Route const &route;
    Cost timeWarpPenalty = 0;

    Matrix<Distance> const &distances = data.distanceMatrix(route.profile());
    Matrix<Duration> const &durations = data.durationMatrix(route.profile());
    bool useDuration = route.unitDurationCost() != 0 || timeWarpPenalty != 0;

    Cost operator()(Visit const &from, Visit const &to) const
    {
        Cost cost = 0;
        if (distanceOnly || route.unitDistanceCost() != 0)
        {
            auto const distance = distances(from.location, to.location);
            cost += route.unitDistanceCost() * static_cast<Cost>(distance);
        }

        if (distanceOnly || !useDuration)
            return cost;

        auto const duration = durations(from.location, to.location);
        cost += route.unitDurationCost()
                * (static_cast<Cost>(duration)
                   + static_cast<Cost>(from.service));
        auto const arrival = from.departure + std::min(duration, MAX_DURATION);
        if (arrival > to.twLate)
            cost += timeWarpPenalty * static_cast<Cost>(arrival - to.twLate);

        return cost;
    }

    // Change in cost when the arc points to a different visit or is
    // travelled by a different vehicle.
    Cost delta(Arc const &arc, Visit const &to) const
    {
        return (*this)(arc.first, to) - arc.second;
    }
};

// Borrow the two blocks of route data for the duration of a single check.
template <bool distanceOnly> struct BinaryOperators::NodePair
{
    BinaryOperators const &ops;
    Route::Node const *uNode;
    Route::Node const *vNode;
    RouteData const &uData;
    RouteData const &vData;
    bool reprice = false;

    Route const *uRoute = uNode->route();
    Route const *vRoute = vNode->route();
    Cost timeWarpPenalty = distanceOnly || !ops.data.hasTimeWindows()
                               ? 0
                               : ops.costEvaluator_->twPenalty(1);
    Costs<distanceOnly> uCosts{ops.data, *uRoute, timeWarpPenalty};
    Costs<distanceOnly> vCosts{ops.data, *vRoute, timeWarpPenalty};

    Arc const *uArcs = &uData.arcs[uNode->pos()];
    Arc const *vArcs = &vData.arcs[vNode->pos()];
    Cost savings = uData.maxSavings + (uRoute == vRoute ? 0 : vData.maxSavings);
    size_t numUVisits = uRoute->numClients() + 2 * uRoute->numShipments();

    Cost swapArcCost(Arc const *first, Arc const *second) const
    {
        return uCosts.delta(first[0], second[1].first)
               + vCosts.delta(second[0], first[1].first);
    }

    Mask exchanges() const
    {
        auto const maxSize = ops.masks_.maxSize;
        if (!maxSize)
            return {};

        Mask mask;

        // Operators already check for overlap. Here we only need the
        // route boundaries and the start depot as an insertion point.
        auto const maxU = uRoute->size() - uNode->pos() - 1;
        size_t maxV = 0;

        // Incoming arcs are shared across all block lengths.
        auto const insertCost = vCosts.delta(vArcs[0], uArcs[0].first);
        Cost swapInCost = 0;
        if (!vNode->isStartDepot())
        {
            maxV = vRoute->size() - vNode->pos() - 1;
            swapInCost = swapArcCost(uArcs - 1, vArcs - 1);
        }

        // Extending either block transfers one more internal arc. Accumulate
        // the change in price as we go.
        Cost uDelta = 0;
        for (size_t numU = 1; numU <= std::min(maxU, maxSize); ++numU)
        {
            auto const &uLast = uArcs[numU - 1];
            if (reprice && numU > 1)
                uDelta += vCosts.delta(uArcs[numU - 2], uLast.first);

            // Closing the gap may also save the vehicle's fixed cost.
            auto const gap = uCosts.delta(uArcs[-1], uArcs[numU].first);
            auto const insert = vCosts.delta(uLast, vArcs[1].first);
            auto const deltaCost = insertCost + gap + insert + uDelta;
            if (numU == numUVisits || deltaCost < savings)
                mask |= ops.masks_.exchanges[numU][0];

            Cost vDelta = 0;
            for (size_t numV = 1; numV <= std::min(maxV, numU); ++numV)
            {
                auto const &vLast = vArcs[numV - 1];
                if (reprice && numV > 1)
                    vDelta += uCosts.delta(vArcs[numV - 2], vLast.first);

                // The last visits now travel on the opposite vehicles.
                auto const swapOutCost = swapArcCost(&vLast, &uLast);
                if (swapInCost + swapOutCost + (uDelta + vDelta) < savings)
                    mask |= ops.masks_.exchanges[numU][numV];
            }
        }

        return mask;
    }

    Mask tails() const
    {
        if (ops.masks_.tails.none() || uRoute == vRoute
            || uNode->trip() + 1 != uRoute->numTrips()
            || vNode->trip() + 1 != vRoute->numTrips())
            return {};

        // The cut arcs suffice when the tails keep their price and both
        // routes stay in use with the same end depot.
        if (reprice || uRoute->endDepot() != vRoute->endDepot()
            || (vNode->isStartDepot() && n(uNode)->isEndDepot())
            || swapArcCost(uArcs, vArcs) < savings)
            return ops.masks_.tails;

        return {};
    }

    Mask reloads() const
    {
        // Removing the only visit may also save the vehicle's fixed cost.
        auto const mask = ops.masks_.reloads;
        if (mask.none() || numUVisits == 1)
            return mask;

        if (vRoute->numTrips() == vRoute->maxTrips())
            return {};

        // Close the gap at U and try each reload depot before and after U.
        auto const &[uVisit, uOutCost] = uArcs[0];
        auto const &[from, vOutCost] = vArcs[0];
        auto const &to = vArcs[1].first;
        auto const gap = uCosts.delta(uArcs[-1], uArcs[1].first);
        auto const limit = savings + vOutCost + uOutCost - gap;
        auto const &vehType = ops.data.vehicleType(vRoute->vehicleType());
        for (auto const depot : vehType.reloadDepots)
        {
            Visit const reload{ops.data.depot(depot).location};
            auto const before = vCosts(from, reload) + vCosts(reload, uVisit);
            auto const after = vCosts(from, uVisit) + vCosts(uVisit, reload);
            if (before + vCosts(uVisit, to) < limit
                || after + vCosts(reload, to) < limit)
                return mask;
        }

        return {};
    }

    Mask candidates() const
    {
        return ops.masks_.unbounded | exchanges() | tails() | reloads();
    }
};

BinaryOperators::Candidates BinaryOperators::select(Mask mask)
{
    // Take the lowest set bit first to preserve the search order.
    size_t count = 0;
    for (auto bits = mask.to_ulong(); bits; bits &= bits - 1)
        candidates_[count++] = operators_[std::countr_zero(bits)];

    return {candidates_.data(), count};
}

void BinaryOperators::add(BinaryOperator &op)
{
    operators_.push_back(&op);
    routes_ = nullptr;  // rebuild the masks in initFilter()
}

void BinaryOperators::shuffle(RandomNumberGenerator &rng)
{
    rng.shuffle(operators_.begin(), operators_.end());
    routes_ = nullptr;  // the masks follow the operator order
}

void BinaryOperators::initFilter(Solution const &solution,
                                 CostEvaluator const &costEvaluator)
{
    using Move = MoveDescriptor;

    if (operators_.size() < 2 || operators_.size() > MAX_OPERATORS)
        return;

    masks_ = {};
    for (size_t idx = 0; idx != operators_.size(); ++idx)
    {
        auto const &[source, bound] = operators_[idx]->description();
        if (source == Move::Source::UNPLANNED)
            masks_.unplanned.set(idx);
        else if (auto const *exchange = std::get_if<Move::Exchange>(&bound))
        {
            auto const [N, M] = *exchange;
            if (!N || M > N || N > MAX_EXCHANGE_SIZE)
                return;

            masks_.maxSize = std::max(masks_.maxSize, N);
            masks_.exchanges[N][M].set(idx);
        }
        else if (std::holds_alternative<Move::Tails>(bound))
            masks_.tails.set(idx);
        else if (std::holds_alternative<Move::Reload>(bound))
            masks_.reloads.set(idx);
        else
            masks_.unbounded.set(idx);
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

    routes_ = solution.routes.data();
    for (auto const &route : solution.routes)
        updateFilter(route);
}

void BinaryOperators::updateFilter(Route const &route)
{
    if (!routes_ || routeData_.empty())
        return;

    auto &info = routeData_[&route - routes_];

    // Comparing against zero leaves a margin of TOL for rounding errors
    // when pricing the boundary and internal arcs.
    auto const cost = costEvaluator_->penalisedCost(route);
    auto const eps = std::numeric_limits<double>::epsilon();
    if (route.empty() || route.fixedVehicleCost() < 0
        || cost * Cost((32 + 2 * masks_.maxSize) * eps) > TOL)
    {
        info.arcs.clear();
        return;
    }

    // Only charge time warp on proposed arcs. All existing time warp
    // is included in the potential savings below.
    Costs<false> const prices{data, route};
    Duration duration = 0;
    info.arcs.resize(route.size());
    info.arcs.back() = {{data.depot(route.endDepot()).location}, 0};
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
        Visit const from{
            at.front().location(), departure, timing.startLate(), service};
        auto const &to = info.arcs[pos].first;
        info.arcs[pos - 1] = {from, prices(from, to)};
        if (route.unitDurationCost() != 0)
            duration += service + prices.durations(from.location, to.location);
    }

    // At best we save all waiting time, overtime and penalties.
    auto const base = route.unitDurationCost() * static_cast<Cost>(duration);
    info.maxSavings
        = cost - (route.distanceCost() + base + route.fixedVehicleCost());
}

bool BinaryOperators::canApply(Route::Node const *uNode) const
{
    return uNode->route() || !routes_ || masks_.unplanned.any();
}

BinaryOperators::Candidates
BinaryOperators::candidates(Route::Node const *uNode, Route::Node const *vNode)
{
    assert(uNode->isClient() || uNode->isPickup());
    assert(vNode->route());

    if (!routes_)
        return operators_;

    auto const *uRoute = uNode->route();
    auto const *vRoute = vNode->route();
    if (!uRoute)
        return select(masks_.unplanned);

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

    auto const &uData = routeData_[uRoute - routes_];
    auto const &vData = routeData_[vRoute - routes_];
    if (uData.arcs.empty() || vData.arcs.empty())
        return operators_;

    auto const reprice
        = uRoute->profile() != vRoute->profile()
          || uRoute->unitDistanceCost() != vRoute->unitDistanceCost()
          || uRoute->unitDurationCost() != vRoute->unitDurationCost();

    // With only a common distance rate, the bound needs no durations.
    if (!reprice && uRoute->unitDurationCost() == 0
        && uRoute->unitDistanceCost() != 0)
    {
        NodePair<true> const pair{*this, uNode, vNode, uData, vData};
        return select(pair.candidates());
    }

    NodePair<false> const pair{*this, uNode, vNode, uData, vData, reprice};
    return select(pair.candidates());
}
