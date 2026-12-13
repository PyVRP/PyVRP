#include "neighbourhood.h"
#include "constants.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

using pyvrp::Activity;
using pyvrp::Cost;
using pyvrp::MAX_VALUE;
using pyvrp::ProblemData;
using pyvrp::search::NeighbourhoodParams;

namespace
{
constexpr size_t BLOCK_SIZE = 64;

// Order by proximity, then the shipment tie-break, then target index.
using Candidate = std::tuple<Cost, Cost, size_t>;

std::array<Cost, 2> closestCosts(std::array<Cost, 2> firstArc,
                                 std::array<Cost, 2> secondArc)
{
    auto const [firstOut, firstIn] = firstArc;
    auto const [secondOut, secondIn] = secondArc;
    return {std::min(firstOut, secondOut), std::min(firstIn, secondIn)};
}

void evaluatePair(ProblemData const &data,
                  size_t firstRequest,
                  size_t secondRequest,
                  auto const &arcs,
                  auto const &consider)
{
    auto const numClients = data.numClients();
    // Clients come first. A shipment's request index is its pickup index.
    if (secondRequest < numClients)
    {
        auto const &from = data.client(firstRequest);
        auto const &to = data.client(secondRequest);
        if (from.group && from.group == to.group)
            return;  // mutually exclusive

        auto const [out, in] = arcs(from, to);
        consider(firstRequest, secondRequest, to.prize, {out, in});
        consider(secondRequest, firstRequest, from.prize, {in, out});
        return;
    }

    auto const numShipments = data.numShipments();
    auto const &to = data.shipment(secondRequest - numClients);
    auto const delivery2 = secondRequest + numShipments;
    if (firstRequest < numClients)
    {
        auto const &from = data.client(firstRequest);
        auto const pickupCosts = arcs(from, to.pickup);
        auto const deliveryCosts = arcs(from, to.delivery);
        auto const [out, in] = closestCosts(pickupCosts, deliveryCosts);

        consider(firstRequest, secondRequest, to.prize, pickupCosts);
        consider(firstRequest, delivery2, to.prize, deliveryCosts);
        consider(secondRequest, firstRequest, from.prize, {in, out});
        return;
    }

    auto const &from = data.shipment(firstRequest - numClients);
    auto const delivery1 = firstRequest + numShipments;
    auto const pickups = arcs(from.pickup, to.pickup);
    auto const pickupDelivery = arcs(from.pickup, to.delivery);
    auto const deliveryPickup = arcs(from.delivery, to.pickup);
    auto const deliveries = arcs(from.delivery, to.delivery);

    auto const toPickup2 = closestCosts(pickups, deliveryPickup);
    auto const toDelivery2 = closestCosts(pickupDelivery, deliveries);
    auto const [fromPickup1, toPickup1] = closestCosts(pickups, pickupDelivery);
    auto const [fromDelivery1, toDelivery1]
        = closestCosts(deliveryPickup, deliveries);

    // Match the closest endpoints first. The cost of connecting
    // the remaining endpoints breaks ties in activity proximity.
    auto const direct = std::minmax(
        {std::ranges::min(pickups), std::ranges::min(deliveries)});
    auto const crossed = std::minmax(
        {std::ranges::min(pickupDelivery), std::ranges::min(deliveryPickup)});
    auto const tieBreak = std::min(direct, crossed).second;

    consider(firstRequest, secondRequest, to.prize, toPickup2, tieBreak);
    consider(firstRequest, delivery2, to.prize, toDelivery2, tieBreak);
    consider(secondRequest,
             firstRequest,
             from.prize,
             {toPickup1, fromPickup1},
             tieBreak);
    consider(secondRequest,
             delivery1,
             from.prize,
             {toDelivery1, fromDelivery1},
             tieBreak);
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
        auto const available = to.twLate - from.twEarly;
        if (distance >= MAX_VALUE || duration >= MAX_VALUE
            || duration > available
            || from.serviceDuration > available - duration)
            return maxCost;

        auto const serviceAndTravel = from.serviceDuration + duration;
        auto const minWait
            = std::max(serviceAndTravel, to.twEarly - from.twLate)
              - serviceAndTravel;
        return unitDistanceCost * static_cast<Cost>(distance)
               + unitDurationCost * static_cast<Cost>(duration + minWait)
               + Cost(params.weightWaitTime * static_cast<double>(minWait));
    };

    auto const arcs = [&](auto const &from, auto const &to)
    {
        std::array best{maxCost, maxCost};
        for (auto const &profile : profiles)
            best = closestCosts(
                best, {arcCost(from, to, profile), arcCost(to, from, profile)});
        return best;
    };

    // Visit each pair once, in column blocks for cache locality.
    auto const numRequests = data.numClients() + data.numShipments();
    for (size_t block = 0; block < numRequests; block += BLOCK_SIZE)
    {
        auto const end = std::min(block + BLOCK_SIZE, numRequests);
        for (size_t firstRequest = 0; firstRequest < end; ++firstRequest)
            for (size_t secondRequest = std::max(block, firstRequest + 1);
                 secondRequest < end;
                 ++secondRequest)
                evaluatePair(data, firstRequest, secondRequest, arcs, consider);
    }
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
    auto const &clients = data.clients();
    auto const numShipments = data.numShipments();
    auto const numRequests = clients.size() + numShipments;
    auto const numNodes = numRequests + numShipments;
    std::vector<std::vector<Candidate>> prox(numRequests);
    if (numRequests < 2)
        return prox;

    // Exclude the owner and, for shipments, its delivery.
    size_t const excluded = numShipments ? 2 : 1;
    auto const numNeighbours
        = std::min(params.numNeighbours, numNodes - excluded);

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
                              std::array<Cost, 2> arcCosts,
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

        // Each row visits client targets first, in increasing index order.
        // The lowest-index member of any group comes first at a given cost.
        if (target < clients.size() && clients[target].group)
            for (auto const &[other, tie, neighbour] : heap)
                if (other == cost
                    && clients[neighbour].group == clients[target].group)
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
