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

    std::vector<std::vector<Candidate>> prox(numClients + numShipments);
    for (auto &row : prox)  // fixed size candidate heaps, as (prox, idx) pairs
        row.resize(numNeighbours, {std::numeric_limits<double>::infinity(), 0});

    if (numNeighbours == 0)
        return prox;

    auto const numRows = params.symmetricProximity ? prox.size() : 0;
    std::vector<Candidate> incoming(numRows,
                                    {std::numeric_limits<Cost>::max(), 0});
    auto outgoing = incoming;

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
        auto best = std::numeric_limits<Cost>::max();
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
    { return std::pair{arcCost(from, to), arcCost(to, from)}; };

    auto const consider
        = [&](size_t source, size_t target, Cost forward, Cost reverse)
    {
        // Neighbours are move candidates: either arc can make a pair useful.
        // Keep the best candidate in each direction as a fallback.
        auto cost
            = params.symmetricProximity ? std::min(forward, reverse) : forward;

        // Subtract the candidate's prize after symmetrising proximity, while
        // preserving the exclusion of infeasible or same-group pairs.
        if (cost != std::numeric_limits<Cost>::max())
            cost -= prizes[target];

        Candidate const candidate{cost, target};
        auto &heap = prox[source];
        if (candidate < heap.front())  // replace worst in heap with candidate
        {                              // if candidate is better
            std::pop_heap(heap.begin(), heap.end());
            heap.back() = candidate;
            std::push_heap(heap.begin(), heap.end());
        }

        if (!params.symmetricProximity)
            return;

        if (forward != std::numeric_limits<Cost>::max())
            outgoing[source] = std::min(outgoing[source], candidate);
        if (reverse != std::numeric_limits<Cost>::max())
            incoming[source] = std::min(incoming[source], candidate);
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
                    auto forward = std::numeric_limits<Cost>::max();
                    auto reverse = std::numeric_limits<Cost>::max();

                    // Same group clients should not be neighbours since only
                    // one can be in the solution at any time.
                    if (!from.group || from.group != to.group)
                    {
                        std::tie(forward, reverse) = proximity(from, to);
                    }

                    consider(client, other, forward, reverse);
                    consider(other, client, reverse, forward);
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
                    consider(client, pickup, toPickup, fromPickup);
                    consider(client, delivery, toDelivery, fromDelivery);

                    auto const toClient = std::min(fromPickup, fromDelivery);
                    auto const fromClient = std::min(toPickup, toDelivery);
                    consider(pickup, client, toClient, fromClient);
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

                    auto toPickup = std::numeric_limits<Cost>::max();
                    auto toDelivery = std::numeric_limits<Cost>::max();
                    auto fromPickup = std::numeric_limits<Cost>::max();
                    auto fromDelivery = std::numeric_limits<Cost>::max();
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
                        fromPickup = std::min(fromPickup, pickup2step);
                        fromDelivery = std::min(fromDelivery, delivery2step);

                        auto const toStep
                            = std::min(pickup2step, delivery2step);
                        auto const fromStepCost
                            = std::min(step2pickup, step2delivery);
                        consider(pickup2, idx, toStep, fromStepCost);
                    }

                    consider(pickup1, pickup2, toPickup, fromPickup);
                    consider(pickup1,
                             pickup2 + numShipments,
                             toDelivery,
                             fromDelivery);
                }

    for (size_t idx = 0; idx != prox.size(); ++idx)
    {
        auto &row = prox[idx];
        std::sort_heap(row.begin(), row.end());

        // A direction is missing exactly when its best candidate ranks below
        // the cutoff. Replacing the worst then also preserves proximity order.
        if (params.symmetricProximity && numNeighbours > 1)
            for (auto const &candidate : {incoming[idx], outgoing[idx]})
                if (candidate.first != std::numeric_limits<Cost>::max()
                    && row.back() < candidate)
                    row.back() = candidate;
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
