#include "neighbourhood.h"
#include "constants.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

using pyvrp::Activity;
using pyvrp::Cost;
using pyvrp::Duration;
using pyvrp::MAX_VALUE;
using pyvrp::ProblemData;
using pyvrp::search::NeighbourhoodParams;

using CostProfile = std::tuple<Cost, Cost, size_t>;
using Candidate = std::tuple<Cost, Cost, size_t>;  // cost, request cost, target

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
    for (auto &row : prox)  // fixed size candidate heaps
        row.resize(numNeighbours,
                   {std::numeric_limits<double>::infinity(), 0, 0});

    if (numNeighbours == 0)
        return prox;

    // We only consider vehicle types with different cost profiles, that is,
    // different unit costs and/or matrix profiles.
    std::vector<CostProfile> profiles;
    for (auto const &vehType : data.vehicleTypes())
        profiles.emplace_back(vehType.unitDistanceCost,
                              vehType.unitDurationCost,
                              vehType.profile);

    std::sort(profiles.begin(), profiles.end());
    profiles.erase(std::unique(profiles.begin(), profiles.end()),
                   profiles.end());

    auto const arcCost = [&](auto const &from, auto const &to)
    {
        auto best = maxCost;
        for (auto const &[unitDistanceCost, unitDurationCost, profile] :
             profiles)
        {
            auto const &dists = data.distanceMatrix(profile);
            auto const &durs = data.durationMatrix(profile);
            auto const edgeDur = durs(from.location, to.location);
            auto const edgeDist = dists(from.location, to.location);
            if (edgeDist >= MAX_VALUE || edgeDur >= MAX_VALUE
                || from.serviceDuration + edgeDur > to.twLate - from.twEarly)
                continue;  // this directed arc is missing or infeasible

            // Clamp before subtracting service to avoid underflow.
            auto const gap = std::max<Duration>(to.twEarly - from.twLate, 0);
            auto const minDur = std::max(edgeDur, gap - from.serviceDuration);
            auto const minWait = minDur - edgeDur;
            auto const cost
                = unitDistanceCost * static_cast<Cost>(edgeDist)
                  + unitDurationCost * static_cast<Cost>(minDur)
                  + Cost(params.weightWaitTime * static_cast<double>(minWait));

            best = std::min(best, cost);
        }

        return best;
    };

    auto const covered = params.symmetricProximity && numNeighbours >= 2;
    std::vector<std::pair<Candidate, Candidate>> best(
        covered ? prox.size() : 0, {{maxCost, 0, 0}, {maxCost, 0, 0}});

    auto const arcs = [&](auto const &from, auto const &to)
    { return std::pair{arcCost(from, to), arcCost(to, from)}; };

    auto const proximity = [&](Cost out, Cost in)
    { return params.symmetricProximity ? std::min(out, in) : out; };

    auto const consider = [&](size_t row,
                              size_t target,
                              Cost prize,
                              Cost out,
                              Cost in,
                              Cost requestCost = 0)
    {
        auto const cost = proximity(out, in);
        Candidate const candidate
            = cost == maxCost ? Candidate{maxCost, 0, target}
                              : Candidate{cost - prize, requestCost, target};

        if (covered)
        {
            auto &[outgoing, incoming] = best[row];
            if (out != maxCost && candidate < outgoing)
                outgoing = candidate;
            if (in != maxCost && candidate < incoming)
                incoming = candidate;
        }

        auto &heap = prox[row];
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
                        std::tie(forward, reverse) = arcs(from, to);

                    consider(client, other, to.prize, forward, reverse);
                    consider(other, client, from.prize, reverse, forward);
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
                    auto const [toPickup, fromPickup] = arcs(from, to.pickup);
                    auto const [toDelivery, fromDelivery]
                        = arcs(from, to.delivery);

                    auto const pickup = numClients + idx;
                    auto const delivery = pickup + numShipments;
                    consider(client, pickup, to.prize, toPickup, fromPickup);
                    consider(
                        client, delivery, to.prize, toDelivery, fromDelivery);
                    consider(pickup,
                             client,
                             from.prize,
                             std::min(fromPickup, fromDelivery),
                             std::min(toPickup, toDelivery));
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

                    auto const [pp, ppBack] = arcs(from.pickup, to.pickup);
                    auto const [pd, pdBack] = arcs(from.pickup, to.delivery);
                    auto const [dp, dpBack] = arcs(from.delivery, to.pickup);
                    auto const [dd, ddBack] = arcs(from.delivery, to.delivery);

                    // Prefer the closer pair of complete requests when their
                    // nearest endpoints tie. Both endpoint pairings count.
                    auto const sum = [&](Cost a, Cost b)
                    { return a == maxCost || b == maxCost ? maxCost : a + b; };
                    auto const requestCost = [&](Cost a, Cost b, Cost c, Cost d)
                    { return std::min(sum(a, d), sum(b, c)); };
                    auto const forward = requestCost(proximity(pp, ppBack),
                                                     proximity(pd, pdBack),
                                                     proximity(dp, dpBack),
                                                     proximity(dd, ddBack));
                    auto const reverse
                        = params.symmetricProximity
                              ? forward
                              : requestCost(ppBack, pdBack, dpBack, ddBack);

                    consider(pickup1,
                             pickup2,
                             to.prize,
                             std::min(pp, dp),
                             std::min(ppBack, dpBack),
                             forward);
                    consider(pickup1,
                             pickup2 + numShipments,
                             to.prize,
                             std::min(pd, dd),
                             std::min(pdBack, ddBack),
                             forward);
                    consider(pickup2,
                             pickup1,
                             from.prize,
                             std::min(ppBack, pdBack),
                             std::min(pp, pd),
                             reverse);
                    consider(pickup2,
                             pickup1 + numShipments,
                             from.prize,
                             std::min(dpBack, ddBack),
                             std::min(dp, dd),
                             reverse);
                }

    for (auto &row : prox)  // from heaps to arrays sorted by proximity
        std::sort_heap(row.begin(), row.end());

    for (size_t idx = 0; idx != best.size(); ++idx)
    {
        // The better of the two is first in the row. Reserve the last slot
        // for the other when it falls outside the ordinary top k.
        auto const &[outgoing, incoming] = best[idx];
        auto const &required = std::max(outgoing, incoming);
        if (std::get<0>(required) != maxCost && prox[idx].back() < required)
            prox[idx].back() = required;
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
        idx -= data.numClients();
        if (idx < data.numShipments())
            return Activity(Activity::ActivityType::PICKUP, idx);
        return Activity(Activity::ActivityType::DELIVERY,
                        idx - data.numShipments());
    };

    // Compute the sorted neighbourhood of each client and pickup.
    auto const proximity = byProximity(data, params, numNeighbours);
    assert(proximity.size() == data.numClients() + data.numShipments());

    // We map the (prox, idx) pairs to activities, implicitly sorted by prox.
    std::unordered_map<Activity, std::vector<Activity>> neighbours;
    neighbours.reserve(proximity.size());

    for (size_t idx = 0; idx != proximity.size(); ++idx)
    {
        auto &neighbourhood = neighbours[idx2activity(idx)];
        neighbourhood.reserve(proximity[idx].size());

        for (auto const &[cost, requestCost, target] : proximity[idx])
            neighbourhood.push_back(idx2activity(target));
    }

    return neighbours;
}
