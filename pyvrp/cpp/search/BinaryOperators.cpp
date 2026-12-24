#include "BinaryOperators.h"
#include "constants.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <limits>
#include <map>
#include <tuple>
#include <variant>

using pyvrp::Cost;
using pyvrp::Matrix;
using pyvrp::ProblemData;
using pyvrp::Shipment;
using pyvrp::search::BinaryOperator;
using pyvrp::search::BinaryOperators;
using pyvrp::search::Route;

namespace
{
constexpr size_t MAX_CACHED_ACTIVITIES = 2048;

std::vector<Shipment::Step> makeVisits(ProblemData const &data, size_t size)
{
    std::vector<Shipment::Step> visits;
    visits.reserve(size);

    for (auto const &client : data.clients())
        visits.emplace_back(client.location,
                            client.twEarly,
                            client.twLate,
                            client.serviceDuration);
    for (auto const &shipment : data.shipments())
        visits.push_back(shipment.pickup);
    for (auto const &shipment : data.shipments())
        visits.push_back(shipment.delivery);

    // Depot service and time windows depend on the trip.
    for (auto const &depot : data.depots())
        visits.emplace_back(depot.location);

    return visits;
}

// On the same route the first block must stop before the second. The
// start depot can only serve as an insertion point.
std::pair<size_t, size_t> exchangeLimits(Route::Node const *uNode,
                                         Route::Node const *vNode)
{
    auto const uPos = uNode->pos();
    auto const vPos = vNode->pos();
    auto maxU = uNode->route()->size() - uPos - 1;
    auto maxV = vPos == 0 ? 0 : vNode->route()->size() - vPos - 1;

    if (uNode->route() == vNode->route())
    {
        if (uPos < vPos)
            maxU = vPos - uPos;
        else if (vPos > 0)
            maxV = uPos - vPos - 1;
    }

    return {maxU, maxV};
}

bool sameRouteEnd(ProblemData const &data,
                  Route const &uRoute,
                  Route const &vRoute)
{
    auto const &uType = data.vehicleType(uRoute.vehicleType());
    auto const &vType = data.vehicleType(vRoute.vehicleType());
    return uType.endDepot == vType.endDepot && uType.twEarly == vType.twEarly
           && uType.twLate == vType.twLate;
}
}  // namespace

bool BinaryOperators::initMasks()
{
    using Source = MoveDescriptor::Source;

    if (operators_.size() < 2 || operators_.size() > MAX_OPERATORS)
        return false;

    exchanges_ = {};
    tails_.reset();
    reloads_.reset();
    other_.reset();
    unplannedClients_.reset();
    unplannedPickups_.reset();

    for (size_t idx = 0; idx != operators_.size(); ++idx)
    {
        auto const &[source, bound] = operators_[idx]->description();
        if (source == Source::ANY || source == Source::UNPLANNED_CLIENT)
            unplannedClients_.set(idx);
        if (source == Source::ANY || source == Source::UNPLANNED_PICKUP)
            unplannedPickups_.set(idx);

        if (source != Source::ANY && source != Source::PLANNED)
            continue;

        if (auto const *exchange
            = std::get_if<MoveDescriptor::Exchange>(&bound))
        {
            auto const [numU, numV] = *exchange;
            if (!numU || numV > numU || numU > MAX_EXCHANGE_SIZE)
                return false;

            maxExchangeSize_ = std::max(maxExchangeSize_, numU);
            exchanges_[numU][numV].set(idx);
        }
        else if (std::holds_alternative<MoveDescriptor::Tails>(bound))
            tails_.set(idx);
        else
        {
            other_.set(idx);
            if (std::holds_alternative<MoveDescriptor::Reload>(bound))
                reloads_.set(idx);
        }
    }

    return true;
}

void BinaryOperators::initTables()
{
    // Opening a route or adding an arc must not save cost by itself.
    for (auto const &vehType : data.vehicleTypes())
        if (vehType.fixedCost < 0)
            return;

    for (size_t profile = 0; profile != data.numProfiles(); ++profile)
        if (std::ranges::min(data.distanceMatrix(profile)) < 0
            || std::ranges::min(data.durationMatrix(profile)) < 0)
            return;

    auto const numActivities
        = data.numClients() + 2 * data.numShipments() + data.numDepots();
    auto const cache
        = std::max(numActivities, data.numLocations()) <= MAX_CACHED_ACTIVITIES;
    auto const size = cache ? numActivities : 0;
    if (!cache)
        visits_ = makeVisits(data, numActivities);

    // Solution stores one route per vehicle in vehicle type order.
    using Key = std::tuple<Cost, Cost, size_t>;
    std::map<Key, size_t> indices;
    routeData_.reserve(data.numVehicles());
    for (auto const &vehType : data.vehicleTypes())
    {
        auto const key = std::make_tuple(vehType.unitDistanceCost,
                                         vehType.unitDurationCost,
                                         vehType.profile);
        auto const [it, inserted] = indices.try_emplace(key, tables_.size());
        if (inserted)
            tables_.push_back({vehType, Matrix<Cost>(size, size)});

        routeData_.insert(
            routeData_.end(), vehType.numAvailable, {it->second, {}, 0});
    }
}

Cost BinaryOperators::arcCost(VehicleType const &vehType,
                              Shipment::Step const &first,
                              Shipment::Step const &second) const
{
    auto const &dists = data.distanceMatrix(vehType.profile);
    auto const &durs = data.durationMatrix(vehType.profile);
    auto const fromLoc = first.location;
    auto const toLoc = second.location;

    Cost cost = 0;
    if (vehType.unitDistanceCost != 0)
        cost += vehType.unitDistanceCost
                * static_cast<Cost>(dists(fromLoc, toLoc));

    if (vehType.unitDurationCost != 0)
    {
        // Charge service on the outgoing arc. With a single cost profile
        // the total service cost stays the same for every exchange.
        auto const service = tables_.size() > 1 ? first.serviceDuration : 0;
        cost += vehType.unitDurationCost
                * (static_cast<Cost>(durs(fromLoc, toLoc))
                   + static_cast<Cost>(service));
    }

    if (data.hasTimeWindows() && costEvaluator_->twPenalty(1) > 0)
    {
        // Even the earliest departure may cause time warp. Cap each
        // summand to keep this lower bound representable as a Duration.
        auto const limit = std::numeric_limits<Duration>::max() / Duration(2);
        auto const departure = std::min(first.twEarly, limit)
                               + std::min(first.serviceDuration, limit);
        auto const arrival = std::min(departure, limit)
                             + std::min(durs(fromLoc, toLoc), limit);
        if (arrival > second.twLate)
            cost += costEvaluator_->twPenalty(arrival - second.twLate);
    }

    return cost;
}

template <bool Cached>
Cost BinaryOperators::cost(Table const &table, size_t from, size_t to) const
{
    if constexpr (Cached)
        return table.costs(from, to);

    return arcCost(table.vehType, visits_[from], visits_[to]);
}

template <bool Cached>
Cost BinaryOperators::swapArcCost(Table const &uTable,
                                  Table const &vTable,
                                  Arc const *uArcs,
                                  Arc const *vArcs) const
{
    auto const &[uIdx, uCost] = uArcs[0];
    auto const &[vIdx, vCost] = vArcs[0];
    return cost<Cached>(uTable, uIdx, vArcs[1].first)
           + cost<Cached>(vTable, vIdx, uArcs[1].first) - uCost - vCost;
}

Cost BinaryOperators::maxSavings(Route const &route) const
{
    if (route.empty())
        return 0;

    // Pricing arcs on demand rarely pays off for infeasible routes.
    if (!tables_.front().costs.size() && !route.isFeasible())
        return -1;

    // The filter compares against zero, leaving a margin of TOL for
    // rounding. Skip it if the error from pricing the boundary arcs and
    // any internal arcs could exceed that margin.
    auto const cost = costEvaluator_->penalisedCost(route);
    auto const internalArcs = tables_.size() > 1 ? 2 * maxExchangeSize_ : 0;
    auto const eps = std::numeric_limits<double>::epsilon();
    if (cost * Cost((32 + internalArcs) * eps) > TOL)
        return -1;

    // The arc costs account for travel and service. At best a move saves
    // all waiting time, overtime and penalties on this route.
    if (route.unitDurationCost() == 0)
        return cost - (route.distanceCost() + route.fixedVehicleCost());

    auto const profile = route.profile();
    auto const &durs = data.durationMatrix(profile);
    Duration duration = 0;
    for (size_t pos = 0; pos + 1 < route.size(); ++pos)
    {
        auto const arc = route.between(pos, pos + 1);
        duration += route.at(pos).duration(profile).duration()
                    + durs(arc.front().location(), arc.back().location());
    }

    auto const base = route.unitDurationCost() * static_cast<Cost>(duration);
    return cost - (route.distanceCost() + base + route.fixedVehicleCost());
}

bool BinaryOperators::canReload(Route const &route,
                                Matrix<Cost> const &costs,
                                size_t uIdx,
                                Arc const *vArcs,
                                Cost savings) const
{
    if (route.empty() || route.numTrips() == route.maxTrips())
        return false;

    // Try each reload depot both before and after U.
    auto const from = vArcs[0].first;
    auto const to = vArcs[1].first;
    auto const &vehType = data.vehicleType(route.vehicleType());
    for (auto const depot : vehType.reloadDepots)
    {
        auto const idx
            = data.activity2idx({Activity::ActivityType::DEPOT, depot});
        if (costs(from, idx) + costs(idx, uIdx) + costs(uIdx, to) < savings
            || costs(from, uIdx) + costs(uIdx, idx) + costs(idx, to) < savings)
            return true;
    }

    return false;
}

BinaryOperators::Mask BinaryOperators::unplanned(Route::Node const *uNode) const
{
    return uNode->isClient() ? unplannedClients_ : unplannedPickups_;
}

BinaryOperators::Candidates BinaryOperators::select(Mask mask)
{
    size_t count = 0;
    auto remaining = mask.to_ulong();
    while (remaining)
    {
        auto const idx = std::countr_zero(remaining);
        candidates_[count++] = operators_[idx];
        remaining &= remaining - 1;  // clear the lowest set bit
    }

    return {candidates_.data(), count};
}

template <bool Cached>
BinaryOperators::Candidates BinaryOperators::filter(Route::Node const *uNode,
                                                    Route::Node const *vNode)
{
    auto const *uRoute = uNode->route();
    auto const *vRoute = vNode->route();
    auto const &uData = routeData_[uRoute - routes_];
    auto const &vData = routeData_[vRoute - routes_];
    if (uData.maxSavings < 0 || vData.maxSavings < 0)
        return operators_;

    auto savings = uData.maxSavings;
    if (uRoute != vRoute)
        savings += vData.maxSavings;
    if (vRoute->empty())
        savings -= vRoute->fixedVehicleCost();  // opening a new route

    auto const &uTable = tables_[uData.tableIdx];
    auto const &vTable = tables_[vData.tableIdx];
    auto const *uArcs = &uData.arcs[uNode->pos()];
    auto const *vArcs = &vData.arcs[vNode->pos()];
    auto const reprice = &uTable != &vTable;
    auto mask = other_;

    // The cut arcs suffice when the tails keep their price and both
    // routes stay in use with the same end depot and time window.
    if (tails_.any() && uRoute != vRoute)
    {
        auto const emptiesRoute
            = vNode->isStartDepot() && n(uNode)->isEndDepot();
        if (emptiesRoute || reprice || !sameRouteEnd(data, *uRoute, *vRoute)
            || swapArcCost<Cached>(uTable, vTable, uArcs, vArcs) < savings)
            mask |= tails_;
    }

    // Incoming arcs are shared across all block lengths.
    auto const [maxU, maxV] = exchangeLimits(uNode, vNode);
    auto const &[uPrev, uInCost] = uData.arcs[uNode->pos() - 1];
    auto const &[vIdx, vOutCost] = vArcs[0];
    auto const insertCost
        = cost<Cached>(vTable, vIdx, uArcs[0].first) - vOutCost;

    Cost swapInCost = 0;
    if (maxV)
        swapInCost = swapArcCost<Cached>(uTable, vTable, uArcs - 1, vArcs - 1);

    // Removing U saves both incident arcs but leaves a gap to close.
    // If this empties the route, we might also save the fixed cost.
    auto const numVisits = uRoute->numClients() + 2 * uRoute->numShipments();
    if (Cached && reloads_.any() && numVisits > 1 && uNode->isClient())
    {
        auto const gap = uTable.costs(uPrev, uArcs[1].first);
        auto const budget
            = savings + vOutCost + uInCost + uArcs[0].second - gap;
        if (!canReload(*vRoute, vTable.costs, uArcs[0].first, vArcs, budget))
            mask &= ~reloads_;
    }

    // Extending either block transfers one more internal arc. Accumulate
    // the change in price as we go.
    Cost uDelta = 0;
    for (size_t numU = 1; numU <= std::min(maxU, maxExchangeSize_); ++numU)
    {
        auto const &uLast = uArcs[numU - 1];
        auto const &[uLastIdx, uOutCost] = uLast;
        auto const uAfter = uArcs[numU].first;
        if (reprice && numU > 1)
        {
            auto const &[prevIdx, prevCost] = uArcs[numU - 2];
            uDelta += cost<Cached>(vTable, prevIdx, uLastIdx) - prevCost;
        }

        // Closing the gap may also save the vehicle's fixed cost.
        auto const gap = cost<Cached>(uTable, uPrev, uAfter);
        auto const insert = cost<Cached>(vTable, uLastIdx, vArcs[1].first);
        auto const deltaCost
            = insertCost + gap - uInCost - uOutCost + insert + uDelta;
        if (numU == numVisits || deltaCost < savings)
            mask |= exchanges_[numU][0];

        Cost vDelta = 0;
        for (size_t numV = 1; numV <= std::min(maxV, numU); ++numV)
        {
            auto const &vLast = vArcs[numV - 1];
            if (reprice && numV > 1)
            {
                auto const &[prevIdx, prevCost] = vArcs[numV - 2];
                vDelta += cost<Cached>(uTable, prevIdx, vLast.first) - prevCost;
            }

            // The last visits now travel on the opposite vehicles.
            auto const swapOutCost
                = swapArcCost<Cached>(vTable, uTable, &uLast, &vLast);
            if (swapInCost + swapOutCost + (uDelta + vDelta) < savings)
                mask |= exchanges_[numU][numV];
        }
    }

    return select(mask);
}

BinaryOperators::BinaryOperators(ProblemData const &data) : data(data) {}

bool BinaryOperators::empty() const { return operators_.empty(); }

std::vector<BinaryOperator *>::const_iterator BinaryOperators::begin() const
{
    return operators_.begin();
}

std::vector<BinaryOperator *>::const_iterator BinaryOperators::end() const
{
    return operators_.end();
}

void BinaryOperators::add(BinaryOperator &op)
{
    operators_.push_back(&op);
    routes_ = nullptr;  // rebuild the masks in initFilter()
}

std::vector<BinaryOperator *> const &BinaryOperators::all() const
{
    return operators_;
}

void BinaryOperators::shuffle(RandomNumberGenerator &rng)
{
    rng.shuffle(operators_.begin(), operators_.end());
    routes_ = nullptr;  // the masks follow the operator order
}

void BinaryOperators::initFilter(Solution const &solution,
                                 CostEvaluator const &costEvaluator)
{
    if (!initMasks())
        return;

    candidates_.resize(operators_.size());

    if (!data.numClients())
    {
        // With only shipments, few blocks contain complete pairs. Only
        // check whether the exchange would split a shipment.
        routes_ = solution.routes.data();
        return;
    }

    if (!costEvaluator_)
        initTables();

    // Only the time warp penalty affects the arc costs.
    auto const updateCosts
        = !costEvaluator_
          || (data.hasTimeWindows()
              && costEvaluator_->twPenalty(1) != costEvaluator.twPenalty(1));
    costEvaluator_ = costEvaluator;

    if (tables_.empty())
        return;

    if (updateCosts && tables_.front().costs.size())
    {
        // Only on-demand pricing needs the visits after initialisation.
        auto const visits = makeVisits(data, tables_.front().costs.numRows());
        for (auto &[vehType, costs] : tables_)
            for (size_t from = 0; from != costs.numRows(); ++from)
                for (size_t to = 0; to != costs.numCols(); ++to)
                    costs(from, to)
                        = arcCost(vehType, visits[from], visits[to]);
    }

    routes_ = solution.routes.data();
    for (auto const &route : solution.routes)
        updateFilter(route);
}

void BinaryOperators::updateFilter(Route const &route)
{
    if (!routes_ || tables_.empty())
        return;

    auto &info = routeData_[&route - routes_];
    info.maxSavings = maxSavings(route);
    if (info.maxSavings < 0)
        return;

    auto const &table = tables_[info.tableIdx];
    info.arcs.resize(route.size());
    auto from = data.activity2idx(route[0]->activity());
    for (size_t pos = 1; pos != route.size(); ++pos)
    {
        auto const to = data.activity2idx(route[pos]->activity());
        auto const outCost = table.costs.size() ? table.costs(from, to)
                                                : cost<false>(table, from, to);
        info.arcs[pos - 1] = {from, outCost};
        from = to;
    }
    info.arcs.back() = {from, 0};  // the end depot has no outgoing arc
}

bool BinaryOperators::canApply(Route::Node const *uNode) const
{
    return uNode->route() || !routes_ || unplanned(uNode).any();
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
        return select(unplanned(uNode));

    // A block cannot move between trips of the same route. Immediately
    // after its predecessor, a relocation does nothing and a swap has no gap.
    if (uRoute == vRoute
        && (uNode->pos() == vNode->pos() + 1 || uNode->trip() != vNode->trip()))
        return select(other_ & ~reloads_);

    if (data.numShipments() > 0)
    {
        // A shipment already on board would be split by the exchange.
        auto const prev = uNode->pos() - 1;
        if (uRoute->numPickups(prev) != uRoute->numDeliveries(prev))
            return select(other_);
    }

    if (uNode->isPickup())
    {
        // The sequence must include the corresponding delivery.
        auto const *delivery = uNode + 1;
        if (delivery->pos() - uNode->pos() >= maxExchangeSize_)
            return select(other_);

        if (uRoute != vRoute || tables_.empty())
            return operators_;
    }

    if (tables_.front().costs.size())
        return filter<true>(uNode, vNode);

    return filter<false>(uNode, vNode);
}
