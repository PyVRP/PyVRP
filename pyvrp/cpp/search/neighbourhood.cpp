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

namespace
{
constexpr size_t BLOCK_SIZE = 64;

// Order by proximity, then the shipment tie-break, then target index.
using Candidate = std::tuple<Cost, Cost, size_t>;

std::pair<Cost, Cost> closestCosts(std::pair<Cost, Cost> firstArc,
                                   std::pair<Cost, Cost> secondArc)
{
    auto const [firstOut, firstIn] = firstArc;
    auto const [secondOut, secondIn] = secondArc;
    return {std::min(firstOut, secondOut), std::min(firstIn, secondIn)};
}

void evaluateClientPairs(ProblemData const &data,
                         auto const &arcs,
                         auto const &consider)
{
    auto const numClients = data.numClients();
    auto const numShipments = data.numShipments();
    // Visit the upper triangle in column blocks for cache locality.
    for (size_t block = 0; block < numClients; block += BLOCK_SIZE)
    {
        auto const end = std::min(block + BLOCK_SIZE, numClients);
        for (size_t client = 0; client < end; ++client)
        {
            auto const &from = data.client(client);
            for (size_t otherClient = std::max(block, client + 1);
                 otherClient < end;
                 ++otherClient)
            {
                auto const &to = data.client(otherClient);
                if (from.group && from.group == to.group)
                    continue;  // mutually exclusive

                auto const [out, in] = arcs(from, to);
                consider(client, otherClient, to.prize, {out, in});
                consider(otherClient, client, from.prize, {in, out});
            }
        }
    }

    for (size_t client = 0; client < numClients; ++client)
    {
        auto const &from = data.client(client);
        for (size_t shipment = 0; shipment < numShipments; ++shipment)
        {
            auto const &to = data.shipment(shipment);
            auto const pickup = numClients + shipment;
            auto const delivery = pickup + numShipments;
            auto const pickupCosts = arcs(from, to.pickup);
            auto const deliveryCosts = arcs(from, to.delivery);
            auto const [toShipment, fromShipment]
                = closestCosts(pickupCosts, deliveryCosts);

            consider(client, pickup, to.prize, pickupCosts);
            consider(client, delivery, to.prize, deliveryCosts);
            consider(pickup, client, from.prize, {fromShipment, toShipment});
        }
    }
}

void evaluateShipmentPairs(ProblemData const &data,
                           auto const &arcs,
                           auto const &consider)
{
    auto const numClients = data.numClients();
    auto const numShipments = data.numShipments();
    for (size_t block = 0; block < numShipments; block += BLOCK_SIZE)
    {
        auto const end = std::min(block + BLOCK_SIZE, numShipments);
        for (size_t firstShipment = 0; firstShipment < end; ++firstShipment)
        {
            auto const &from = data.shipment(firstShipment);
            auto const pickup1 = numClients + firstShipment;
            auto const delivery1 = pickup1 + numShipments;
            for (size_t secondShipment = std::max(block, firstShipment + 1);
                 secondShipment < end;
                 ++secondShipment)
            {
                auto const &to = data.shipment(secondShipment);
                auto const pickups = arcs(from.pickup, to.pickup);
                auto const pickupDelivery = arcs(from.pickup, to.delivery);
                auto const deliveryPickup = arcs(from.delivery, to.pickup);
                auto const deliveries = arcs(from.delivery, to.delivery);

                auto const pickup2Costs = closestCosts(pickups, deliveryPickup);
                auto const delivery2Costs
                    = closestCosts(pickupDelivery, deliveries);
                auto const [fromPickup1, toPickup1]
                    = closestCosts(pickups, pickupDelivery);
                auto const [fromDelivery1, toDelivery1]
                    = closestCosts(deliveryPickup, deliveries);

                // Match the closest endpoints first. The cost of connecting
                // the remaining endpoints breaks ties in activity proximity.
                auto const betweenPickups
                    = std::min(pickups.first, pickups.second);
                auto const betweenDeliveries
                    = std::min(deliveries.first, deliveries.second);
                auto const pickupToDelivery
                    = std::min(pickupDelivery.first, pickupDelivery.second);
                auto const deliveryToPickup
                    = std::min(deliveryPickup.first, deliveryPickup.second);
                auto const direct
                    = std::minmax(betweenPickups, betweenDeliveries);
                auto const crossed
                    = std::minmax(pickupToDelivery, deliveryToPickup);
                auto const tieBreak = std::min(direct, crossed).second;

                auto const pickup2 = numClients + secondShipment;
                auto const delivery2 = pickup2 + numShipments;
                consider(pickup1, pickup2, to.prize, pickup2Costs, tieBreak);
                consider(
                    pickup1, delivery2, to.prize, delivery2Costs, tieBreak);
                consider(pickup2,
                         pickup1,
                         from.prize,
                         {toPickup1, fromPickup1},
                         tieBreak);
                consider(pickup2,
                         delivery1,
                         from.prize,
                         {toDelivery1, fromDelivery1},
                         tieBreak);
            }
        }
    }
}

void computeProximities(ProblemData const &data,
                        NeighbourhoodParams const &params,
                        auto const &consider)
{
    auto const maxCost = std::numeric_limits<Cost>::max();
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

    auto const arcCost
        = [&](auto const &from, auto const &to, auto const &costProfile)
    {
        auto const &[unitDistanceCost, unitDurationCost, profile] = costProfile;
        auto const distance
            = data.distanceMatrix(profile)(from.location, to.location);
        auto const duration
            = data.durationMatrix(profile)(from.location, to.location);
        if (distance >= MAX_VALUE || duration >= MAX_VALUE
            || from.serviceDuration + duration > to.twLate - from.twEarly)
            return maxCost;

        // Clamp before subtracting service to avoid underflow.
        auto const gap = std::max<Duration>(to.twEarly - from.twLate, 0);
        auto const minDur = std::max(duration, gap - from.serviceDuration);
        auto const minWait = minDur - duration;
        return unitDistanceCost * static_cast<Cost>(distance)
               + unitDurationCost * static_cast<Cost>(minDur)
               + Cost(params.weightWaitTime * static_cast<double>(minWait));
    };

    auto const arcs = [&](auto const &from, auto const &to)
    {
        std::pair best{maxCost, maxCost};
        for (auto const &profile : profiles)
            best = closestCosts(
                best, {arcCost(from, to, profile), arcCost(to, from, profile)});
        return best;
    };

    evaluateClientPairs(data, arcs, consider);
    evaluateShipmentPairs(data, arcs, consider);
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
std::vector<std::vector<Candidate>>
selectCandidates(ProblemData const &data, NeighbourhoodParams const &params)
{
    auto const numClients = data.numClients();
    auto const numShipments = data.numShipments();
    auto const numRequests = numClients + numShipments;
    auto const numNodes = numRequests + numShipments;
    std::vector<std::vector<Candidate>> prox(numRequests);
    if (numRequests < 2)
        return prox;

    // Exclude the owner and, for shipments, its delivery.
    size_t const excluded = numShipments ? 2 : 1;
    auto const numNeighbours
        = std::min(params.numNeighbours, numNodes - excluded);

    auto const numGroups = data.numGroups();
    std::vector<size_t> groups(numNodes, numGroups);
    for (size_t group = 0; group < numGroups; ++group)
        for (auto client : data.group(group))
            groups[client] = group;

    auto const maxCost = std::numeric_limits<Cost>::max();
    Candidate const empty{maxCost, 0, numNodes};
    for (auto &row : prox)
        row.reserve(numNeighbours);

    auto const coverDirections
        = params.symmetricProximity && numNeighbours >= 2;
    std::vector<std::pair<Candidate, Candidate>> bestByDirection(
        coverDirections ? prox.size() : 0, {empty, empty});

    auto const consider = [&](size_t row,
                              size_t target,
                              Cost prize,
                              std::pair<Cost, Cost> arcCosts,
                              Cost tieBreak = 0)
    {
        auto const [out, in] = arcCosts;
        auto cost = params.symmetricProximity ? std::min(out, in) : out;
        if (cost == maxCost)
            return;
        cost -= prize;

        Candidate const candidate{cost, tieBreak, target};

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
        auto const group = groups[target];
        if (group < numGroups)
            for (auto const &[other, tie, neighbour] : heap)
                if (other == cost && groups[neighbour] == group)
                    return;

        if (full)
        {
            std::pop_heap(heap.begin(), heap.end());
            heap.pop_back();
        }

        heap.push_back(candidate);
        std::push_heap(heap.begin(), heap.end());
    };

    computeProximities(data, params, consider);

    // The closer direction is already in the heap. Reserve a slot for the
    // other if the cutoff or a group tie displaced it.
    for (size_t request = 0; request < bestByDirection.size(); ++request)
    {
        auto &row = prox[request];
        auto const &[outgoing, incoming] = bestByDirection[request];
        auto const &required = std::max(outgoing, incoming);
        if (required == empty
            || std::find(row.begin(), row.end(), required) != row.end())
            continue;

        if (row.size() == numNeighbours)
            row.front() = required;
        else
            row.push_back(required);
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
    auto const numClients = data.numClients();
    auto const numShipments = data.numShipments();
    auto prox = selectCandidates(data, params);

    std::vector<Activity> activities;
    activities.reserve(numClients + 2 * numShipments);
    for (size_t client = 0; client < numClients; ++client)
        activities.emplace_back(Activity::ActivityType::CLIENT, client);
    for (size_t shipment = 0; shipment < numShipments; ++shipment)
        activities.emplace_back(Activity::ActivityType::PICKUP, shipment);
    for (size_t shipment = 0; shipment < numShipments; ++shipment)
        activities.emplace_back(Activity::ActivityType::DELIVERY, shipment);

    std::unordered_map<Activity, std::vector<Activity>> neighbours;
    neighbours.reserve(prox.size());
    for (size_t request = 0; request != prox.size(); ++request)
    {
        auto &row = prox[request];
        std::sort(row.begin(), row.end());

        auto &neighbourhood = neighbours[activities[request]];
        neighbourhood.reserve(row.size());
        for (auto const &[cost, tie, target] : row)
            neighbourhood.push_back(activities[target]);
    }

    return neighbours;
}
