#include "neighbourhood.h"
#include "constants.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

using pyvrp::Activity;
using pyvrp::Cost;
using pyvrp::Duration;
using pyvrp::MAX_VALUE;
using pyvrp::ProblemData;
using pyvrp::VehicleType;
using pyvrp::search::NeighbourhoodParams;

using Key = std::tuple<Cost, Cost, size_t>;
using Candidate = std::pair<Cost, size_t>;

namespace
{
constexpr size_t BLOCK_SIZE = 64;

/**
 * Computes the closest activities for each neighbourhood, keeping only the
 * best candidates as pairs are evaluated. Proximity is based on [1]_, but
 * generalised to additional VRP variants.
 *
 * References
 * ----------
 * .. [1] Vidal, T., Crainic, T. G., Gendreau, M., and Prins, C. (2013). A
 *        hybrid genetic algorithm with adaptive diversity management for a
 *        large class of vehicle routing problems with time-windows.
 *        *Computers & Operations Research*, 40(1), 475 - 489.
 */
std::vector<std::vector<Candidate>>
byProximity(ProblemData const &data,
            NeighbourhoodParams const &params,
            size_t numNeighbours)
{
    auto const numClients = data.numClients();
    auto const numShipments = data.numShipments();
    auto const maxCost = std::numeric_limits<Cost>::max();

    std::vector<std::vector<Candidate>> prox(numClients + numShipments);
    for (auto &row : prox)  // fixed size candidate heaps, as (prox, idx) pairs
        row.resize(numNeighbours, {std::numeric_limits<double>::infinity(), 0});

    if (numNeighbours == 0)
        return prox;

    std::vector<Cost> prizes(numClients + 2 * numShipments);
    for (size_t idx = 0; idx != numClients; ++idx)
        prizes[idx] = data.client(idx).prize;
    for (size_t idx = 0; idx != numShipments; ++idx)
        prizes[numClients + idx] = prizes[numClients + numShipments + idx]
            = data.shipment(idx).prize;

    // We only consider vehicle types with different cost profiles, that is,
    // different unit costs and/or matrix profiles.
    std::vector<VehicleType const *> vehicleTypes;
    std::set<Key> seen;
    for (auto const &vehType : data.vehicleTypes())
    {
        auto const key = std::make_tuple(vehType.unitDistanceCost,
                                         vehType.unitDurationCost,
                                         vehType.profile);
        if (seen.insert(key).second)
            vehicleTypes.push_back(&vehType);
    }

    auto const arcCost = [&](auto const &from, auto const &to)
    {
        auto best = maxCost;
        for (auto const *vehType : vehicleTypes)
        {
            auto const &dists = data.distanceMatrix(vehType->profile);
            auto const &durs = data.durationMatrix(vehType->profile);
            auto const edgeDur = durs(from.location, to.location);
            auto const edgeDist = dists(from.location, to.location);
            if (edgeDist >= MAX_VALUE || edgeDur >= MAX_VALUE)
                continue;  // this directed arc is missing

            if (from.serviceDuration + edgeDur > to.twLate - from.twEarly)
                continue;  // this edge is not feasible

            // Clamp before subtracting service to avoid underflow.
            auto const gap = std::max<Duration>(to.twEarly - from.twLate, 0);
            auto const minDur = std::max(edgeDur, gap - from.serviceDuration);
            auto const minWait = minDur - edgeDur;
            auto const cost
                = vehType->unitDistanceCost * static_cast<Cost>(edgeDist)
                  + vehType->unitDurationCost * static_cast<Cost>(minDur)
                  + Cost(params.weightWaitTime * static_cast<double>(minWait));

            best = std::min(best, cost);
        }

        return best;
    };

    auto const proximity = [&](auto const &from, auto const &to)
    {
        auto forward = arcCost(from, to);
        auto reverse = arcCost(to, from);

        // Neighbours are move candidates: either arc can make a pair useful.
        // For example, relocating U after V uses the arc (V, U), not (U, V).
        if (params.symmetricProximity)
            forward = reverse = std::min(forward, reverse);

        return std::pair{forward, reverse};
    };

    auto const consider = [&](auto &heap, Candidate candidate)
    {
        // Subtract the candidate's prize after symmetrising proximity, while
        // preserving the exclusion of infeasible or same-group pairs.
        if (candidate.first != maxCost)
            candidate.first -= prizes[candidate.second];

        if (candidate < heap.front())  // replace worst in heap with candidate
        {                              // if candidate is better
            std::pop_heap(heap.begin(), heap.end());
            heap.back() = candidate;
            std::push_heap(heap.begin(), heap.end());
        }
    };

    // Client-client blocks, including the diagonal's upper triangle. We iterate
    // in blocks because that significantly improves cache locality.
    for (size_t block1 = 0; block1 < numClients; block1 += BLOCK_SIZE)
        for (size_t block2 = block1; block2 < numClients; block2 += BLOCK_SIZE)
            for (size_t client = block1;
                 client < std::min(block1 + BLOCK_SIZE, numClients);
                 ++client)
            {
                auto const &from = data.client(client);
                for (size_t other = std::max(client + 1, block2);
                     other < std::min(block2 + BLOCK_SIZE, numClients);
                     ++other)
                {
                    auto const &to = data.client(other);
                    auto forward = maxCost;
                    auto reverse = maxCost;

                    // Same group clients should not be neighbours since only
                    // one can be in the solution at any time.
                    if (!from.group || from.group != to.group)
                        std::tie(forward, reverse) = proximity(from, to);

                    consider(prox[client], {forward, other});
                    consider(prox[other], {reverse, client});
                }
            }

    // Rectangular client-shipment blocks.
    for (size_t block1 = 0; block1 < numClients; block1 += BLOCK_SIZE)
        for (size_t block2 = 0; block2 < numShipments; block2 += BLOCK_SIZE)
            for (size_t client = block1;
                 client < std::min(block1 + BLOCK_SIZE, numClients);
                 ++client)
            {
                auto const &from = data.client(client);
                for (size_t idx = block2;
                     idx < std::min(block2 + BLOCK_SIZE, numShipments);
                     ++idx)
                {
                    auto const &to = data.shipment(idx);
                    auto const [toPickup, fromPickup]
                        = proximity(from, to.pickup);
                    auto const [toDelivery, fromDelivery]
                        = proximity(from, to.delivery);

                    auto const pickup = numClients + idx;
                    auto const delivery = pickup + numShipments;
                    consider(prox[client], {toPickup, pickup});
                    consider(prox[client], {toDelivery, delivery});

                    auto const toClient = std::min(fromPickup, fromDelivery);
                    consider(prox[pickup], {toClient, client});
                }
            }

    // Shipment-shipment blocks. We keep shipment's pickup and delivery steps
    // together.
    for (size_t block1 = numClients; block1 < prox.size(); block1 += BLOCK_SIZE)
        for (size_t block2 = block1; block2 < prox.size(); block2 += BLOCK_SIZE)
            for (size_t pickup1 = block1;
                 pickup1 < std::min(block1 + BLOCK_SIZE, prox.size());
                 ++pickup1)
                for (size_t pickup2 = std::max(pickup1 + 1, block2);
                     pickup2 < std::min(block2 + BLOCK_SIZE, prox.size());
                     ++pickup2)
                {
                    auto const &from = data.shipment(pickup1 - numClients);
                    auto const &to = data.shipment(pickup2 - numClients);

                    auto toPickup = maxCost;
                    auto toDelivery = maxCost;
                    for (auto const &[fromStep, idx] :
                         {std::pair{from.pickup, pickup1},
                          std::pair{from.delivery, pickup1 + numShipments}})
                    {
                        auto const [step2pickup, pickup2step]
                            = proximity(fromStep, to.pickup);
                        auto const [step2delivery, delivery2step]
                            = proximity(fromStep, to.delivery);

                        toPickup = std::min(toPickup, step2pickup);
                        toDelivery = std::min(toDelivery, step2delivery);

                        auto const toStep
                            = std::min(pickup2step, delivery2step);
                        consider(prox[pickup2], {toStep, idx});
                    }

                    consider(prox[pickup1], {toPickup, pickup2});
                    consider(prox[pickup1],
                             {toDelivery, pickup2 + numShipments});
                }

    for (auto &row : prox)  // from heaps to arrays sorted by proximity
        std::sort_heap(row.begin(), row.end());

    if (!params.symmetricProximity || numNeighbours < 2)
        return prox;

    // Check direction coverage after selecting neighbours, keeping the pair
    // loop free of direction tracking. Most rows need only their first pair.
    auto const step = [&](size_t idx) -> pyvrp::Shipment::Step
    {
        if (idx < numClients)
        {
            auto const &client = data.client(idx);
            return {client.location,
                    client.twEarly,
                    client.twLate,
                    client.serviceDuration};
        }
        idx -= numClients;
        return idx < numShipments ? data.shipment(idx).pickup
                                  : data.shipment(idx - numShipments).delivery;
    };

    auto const directed = [&](size_t source, size_t target)
    {
        auto const from = step(source);
        auto const to = step(target);
        auto forward = arcCost(from, to);
        auto reverse = arcCost(to, from);
        if (source >= numClients)
        {
            auto const delivery = step(source + numShipments);
            forward = std::min(forward, arcCost(delivery, to));
            reverse = std::min(reverse, arcCost(to, delivery));
        }
        return std::pair{forward, reverse};
    };

    for (size_t idx = 0; idx != prox.size(); ++idx)
    {
        auto &row = prox[idx];
        bool hasOutgoing = false;
        bool hasIncoming = false;
        for (auto const &[cost, target] : row)
        {
            if (cost == maxCost)
                break;
            auto const [forward, reverse] = directed(idx, target);
            hasOutgoing |= forward != maxCost;
            hasIncoming |= reverse != maxCost;
            if (hasOutgoing && hasIncoming)
                break;
        }
        if (hasOutgoing == hasIncoming)
            continue;

        Candidate best{maxCost, 0};
        for (size_t target = 0; target != prizes.size(); ++target)
        {
            if (target == idx
                || (idx >= numClients && target == idx + numShipments))
                continue;
            if (idx < numClients && target < numClients
                && data.client(idx).group
                && data.client(idx).group == data.client(target).group)
                continue;

            auto const [outgoing, incoming] = directed(idx, target);
            auto const missing = hasOutgoing ? incoming : outgoing;
            if (missing != maxCost)
                best = std::min(
                    best,
                    Candidate{std::min(outgoing, incoming) - prizes[target],
                              target});
        }

        // A missing direction's best candidate ranks after the selected
        // neighbours, so replacing the last entry preserves proximity order.
        if (best.first != maxCost)
            row.back() = best;
    }

    return prox;
}
}  // namespace

NeighbourhoodParams::NeighbourhoodParams(double weightWaitTime,
                                         size_t numNeighbours,
                                         bool symmetricProximity)
    : weightWaitTime(weightWaitTime),
      numNeighbours(numNeighbours),
      symmetricProximity(symmetricProximity)
{
    if (numNeighbours == 0)
        throw std::invalid_argument("num_neighbours == 0 not understood.");
}

std::unordered_map<Activity, std::vector<Activity>>
pyvrp::search::computeNeighbours(ProblemData const &data,
                                 NeighbourhoodParams const &params)
{
    // Every row excludes its own activity. Pickups also exclude their delivery.
    // Use the smallest number of available neighbours across rows, and clamp to
    // avoid underflow when there are no activities.
    auto const numNodes = data.numClients() + 2 * data.numShipments();
    size_t const numExcluded = data.numShipments() ? 2 : 1;
    auto const maxNeighbours = std::max(numNodes, numExcluded) - numExcluded;
    auto const numNeighbours = std::min(params.numNeighbours, maxNeighbours);

    auto const idx2activity = [&](size_t idx)
    {
        if (idx < data.numClients())
            return Activity(Activity::ActivityType::CLIENT, idx);
        else if (idx < data.numClients() + data.numShipments())
        {
            idx -= data.numClients();
            return Activity(Activity::ActivityType::PICKUP, idx);
        }
        else
        {
            idx -= data.numClients();
            idx -= data.numShipments();
            return Activity(Activity::ActivityType::DELIVERY, idx);
        }
    };

    // Neighbourhood, as a vector of (prox, idx) pairs sorted by prox, for each
    // client and pickup.
    auto const proximity = byProximity(data, params, numNeighbours);
    assert(proximity.size() == data.numClients() + data.numShipments());

    // We map the (prox, idx) pairs to activities, implicitly sorted by prox.
    std::unordered_map<Activity, std::vector<Activity>> neighbours;
    neighbours.reserve(proximity.size());

    for (size_t idx = 0; idx != proximity.size(); ++idx)
    {
        auto &neighbourhood = neighbours[idx2activity(idx)];
        neighbourhood.reserve(proximity[idx].size());

        for (auto const &[_, target] : proximity[idx])
            neighbourhood.push_back(idx2activity(target));
    }

    return neighbours;
}
