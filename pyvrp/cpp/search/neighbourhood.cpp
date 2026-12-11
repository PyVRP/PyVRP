#include "neighbourhood.h"
#include "constants.h"

#include <algorithm>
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
std::unordered_map<Activity, std::vector<Activity>>
pyvrp::search::computeNeighbours(ProblemData const &data,
                                 NeighbourhoodParams const &params)
{
    auto const numClients = data.numClients();
    auto const numShipments = data.numShipments();
    auto const numRequests = numClients + numShipments;
    auto const numNodes = numRequests + numShipments;
    // Exclude the owner and, for shipments, its delivery.
    size_t const excluded = numShipments ? 2 : 1;
    auto const numNeighbours = std::min(
        params.numNeighbours, std::max(numNodes, excluded) - excluded);

    // Give each ungrouped client its own group for the pair comparisons.
    auto const numGroups = data.numGroups();
    std::vector<size_t> groups(numNodes, numGroups);
    for (size_t idx = 0; idx < numClients; ++idx)
        groups[idx] = data.client(idx).group.value_or(numGroups + idx);

    auto const maxCost = std::numeric_limits<Cost>::max();
    // Order by proximity, then complete request cost, then target index.
    using Candidate = std::tuple<Cost, Cost, size_t>;
    Candidate const empty{maxCost, 0, numNodes};
    std::vector<std::vector<Candidate>> prox(numRequests);
    for (auto &row : prox)
        row.reserve(numNeighbours);

    // We only consider vehicle types with different cost profiles, that is,
    // different unit costs and/or matrix profiles.
    std::vector<std::tuple<Cost, Cost, size_t>> profiles;
    for (auto const &vehType : data.vehicleTypes())
        profiles.emplace_back(vehType.unitDistanceCost,
                              vehType.unitDurationCost,
                              vehType.profile);

    std::sort(profiles.begin(), profiles.end());
    profiles.erase(std::unique(profiles.begin(), profiles.end()),
                   profiles.end());

    auto const arcs = [&](auto const &from, auto const &to)
    {
        Cost out = maxCost, in = maxCost;
        for (auto const &[unitDistanceCost, unitDurationCost, profile] :
             profiles)
        {
            auto const &dists = data.distanceMatrix(profile);
            auto const &durs = data.durationMatrix(profile);
            auto const arcCost = [&](auto const &u, auto const &v)
            {
                auto const edgeDist = dists(u.location, v.location);
                auto const edgeDur = durs(u.location, v.location);
                if (edgeDist >= MAX_VALUE || edgeDur >= MAX_VALUE
                    || u.serviceDuration + edgeDur > v.twLate - u.twEarly)
                    return maxCost;

                // Clamp before subtracting service to avoid underflow.
                auto const gap = std::max<Duration>(v.twEarly - u.twLate, 0);
                auto const minDur = std::max(edgeDur, gap - u.serviceDuration);
                auto const minWait = minDur - edgeDur;
                return unitDistanceCost * static_cast<Cost>(edgeDist)
                       + unitDurationCost * static_cast<Cost>(minDur)
                       + Cost(params.weightWaitTime
                              * static_cast<double>(minWait));
            };

            out = std::min(out, arcCost(from, to));
            in = std::min(in, arcCost(to, from));
        }
        return std::pair{out, in};
    };

    auto const coverDirections
        = params.symmetricProximity && numNeighbours >= 2;
    std::vector<std::pair<Candidate, Candidate>> bestByDirection(
        coverDirections ? prox.size() : 0, {empty, empty});

    auto const consider = [&](size_t row,
                              size_t target,
                              Cost prize,
                              Cost out,
                              Cost in,
                              Cost requestCost = 0)
    {
        auto cost = params.symmetricProximity ? std::min(out, in) : out;
        if (cost != maxCost)
            cost -= prize;
        else if (numGroups != 0)
            return;

        Candidate const candidate{cost, requestCost, target};

        if (coverDirections)
        {
            auto &[outgoing, incoming] = bestByDirection[row];
            if (out != maxCost && candidate < outgoing)
                outgoing = candidate;
            if (in != maxCost && candidate < incoming)
                incoming = candidate;
        }

        auto &heap = prox[row];
        auto const full = heap.size() == numNeighbours;
        if (full && !(candidate < heap.front()))
            return;

        // Group members arrive in index order. Keep the first at each score.
        if (auto const group = groups[target]; group < numGroups)
            for (auto const &[other, tie, idx] : heap)
                if (other == cost && groups[idx] == group)
                    return;

        if (full)
        {
            std::pop_heap(heap.begin(), heap.end());
            heap.back() = candidate;
        }
        else
            heap.push_back(candidate);
        std::push_heap(heap.begin(), heap.end());
    };

    // Scan the upper triangle in blocks for cache locality.
    constexpr size_t BLOCK_SIZE = 64;
    for (size_t bi = 0; bi < numRequests; bi += BLOCK_SIZE)
        for (size_t bj = bi; bj < numRequests; bj += BLOCK_SIZE)
        {
            auto const rowEnd = std::min(bi + BLOCK_SIZE, numRequests);
            auto const end = std::min(bj + BLOCK_SIZE, numRequests);
            auto const clientsEnd = std::min(end, numClients);
            for (size_t i = bi; i < std::min(rowEnd, numClients); ++i)
            {
                auto const &from = data.client(i);
                size_t j = std::max(i + 1, bj);
                for (; j < clientsEnd; ++j)
                {
                    auto const &to = data.client(j);
                    if (groups[i] == groups[j])
                        continue;  // mutually exclusive

                    auto const [out, in] = arcs(from, to);
                    consider(i, j, to.prize, out, in);
                    consider(j, i, from.prize, in, out);
                }

                for (; j < end; ++j)
                {
                    auto const &to = data.shipment(j - numClients);
                    auto const [toPickup, fromPickup] = arcs(from, to.pickup);
                    auto const [toDelivery, fromDelivery]
                        = arcs(from, to.delivery);
                    consider(i, j, to.prize, toPickup, fromPickup);
                    consider(i,
                             j + numShipments,
                             to.prize,
                             toDelivery,
                             fromDelivery);
                    consider(j,
                             i,
                             from.prize,
                             std::min(fromPickup, fromDelivery),
                             std::min(toPickup, toDelivery));
                }
            }

            for (size_t i = std::max(bi, numClients); i < rowEnd; ++i)
            {
                auto const &from = data.shipment(i - numClients);
                for (size_t j = std::max(i + 1, bj); j < end; ++j)
                {
                    auto const &to = data.shipment(j - numClients);
                    auto const [pp, ppBack] = arcs(from.pickup, to.pickup);
                    auto const [pd, pdBack] = arcs(from.pickup, to.delivery);
                    auto const [dp, dpBack] = arcs(from.delivery, to.pickup);
                    auto const [dd, ddBack] = arcs(from.delivery, to.delivery);

                    // Break endpoint ties by the cheaper complete request
                    // pairing.
                    auto const sum = [&](Cost a, Cost b)
                    { return a == maxCost || b == maxCost ? maxCost : a + b; };
                    auto const paired = [&](Cost a, Cost b, Cost c, Cost d)
                    { return std::min(sum(a, d), sum(b, c)); };
                    Cost forward, reverse;
                    if (params.symmetricProximity)
                        forward = reverse = paired(std::min(pp, ppBack),
                                                   std::min(pd, pdBack),
                                                   std::min(dp, dpBack),
                                                   std::min(dd, ddBack));
                    else
                    {
                        forward = paired(pp, pd, dp, dd);
                        reverse = paired(ppBack, pdBack, dpBack, ddBack);
                    }
                    consider(i,
                             j,
                             to.prize,
                             std::min(pp, dp),
                             std::min(ppBack, dpBack),
                             forward);
                    consider(i,
                             j + numShipments,
                             to.prize,
                             std::min(pd, dd),
                             std::min(pdBack, ddBack),
                             forward);
                    consider(j,
                             i,
                             from.prize,
                             std::min(ppBack, pdBack),
                             std::min(pp, pd),
                             reverse);
                    consider(j,
                             i + numShipments,
                             from.prize,
                             std::min(dpBack, ddBack),
                             std::min(dp, dd),
                             reverse);
                }
            }
        }

    // The closer direction is already in the heap. Reserve a slot for the
    // other if the cutoff or a group tie displaced it.
    for (size_t idx = 0; idx < bestByDirection.size(); ++idx)
    {
        auto &row = prox[idx];
        auto const &[outgoing, incoming] = bestByDirection[idx];
        auto const &required = std::max(outgoing, incoming);
        if (required == empty
            || std::find(row.begin(), row.end(), required) != row.end())
            continue;

        if (row.size() == numNeighbours)
            row.front() = required;
        else
            row.push_back(required);
    }

    auto const idx2activity = [&](size_t idx)
    {
        if (idx < numClients)
            return Activity(Activity::ActivityType::CLIENT, idx);
        idx -= numClients;
        if (idx < numShipments)
            return Activity(Activity::ActivityType::PICKUP, idx);
        return Activity(Activity::ActivityType::DELIVERY, idx - numShipments);
    };

    std::unordered_map<Activity, std::vector<Activity>> neighbours;
    neighbours.reserve(numRequests);
    for (size_t idx = 0; idx != prox.size(); ++idx)
    {
        auto &row = prox[idx];
        std::sort(row.begin(), row.end());

        auto &neighbourhood = neighbours[idx2activity(idx)];
        neighbourhood.reserve(row.size());
        for (auto const &[cost, tie, target] : row)
            neighbourhood.push_back(idx2activity(target));
    }

    return neighbours;
}
