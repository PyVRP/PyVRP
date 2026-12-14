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
struct Candidate
{
    Cost cost;
    Cost tieBreak;
    size_t target;

    auto operator<=>(Candidate const &) const = default;
};

std::array<Cost, 2> closestCosts(std::array<Cost, 2> firstArc,
                                 std::array<Cost, 2> secondArc)
{
    auto const [firstOut, firstIn] = firstArc;
    auto const [secondOut, secondIn] = secondArc;
    return {std::min(firstOut, secondOut), std::min(firstIn, secondIn)};
}

void evaluatePair(std::vector<pyvrp::Client> const &clients,
                  std::vector<pyvrp::Shipment> const &shipments,
                  size_t first,
                  size_t second,
                  auto const &arcs,
                  auto const &consider)
{
    auto const numClients = clients.size();

    // Clients come first. A shipment's request index is its pickup index.
    if (second < numClients)
    {
        auto const &from = clients[first];
        auto const &to = clients[second];
        if (from.group && from.group == to.group)
            return;  // mutually exclusive

        auto const [out, in] = arcs(from, to);
        consider(first, second, to.prize, {out, in});
        consider(second, first, from.prize, {in, out});
        return;
    }

    auto const numShipments = shipments.size();
    auto const &to = shipments[second - numClients];
    auto const delivery2 = second + numShipments;
    if (first < numClients)
    {
        auto const &from = clients[first];
        auto const pickupCosts = arcs(from, to.pickup);
        auto const deliveryCosts = arcs(from, to.delivery);
        auto const [out, in] = closestCosts(pickupCosts, deliveryCosts);

        consider(first, second, to.prize, pickupCosts);
        consider(first, delivery2, to.prize, deliveryCosts);
        consider(second, first, from.prize, {in, out});
        return;
    }

    auto const &from = shipments[first - numClients];
    auto const delivery1 = first + numShipments;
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

    consider(first, second, to.prize, toPickup2, tieBreak);
    consider(first, delivery2, to.prize, toDelivery2, tieBreak);
    consider(second, first, from.prize, {toPickup1, fromPickup1}, tieBreak);
    consider(
        second, delivery1, from.prize, {toDelivery1, fromDelivery1}, tieBreak);
}

void computeProximities(ProblemData const &data,
                        NeighbourhoodParams const &params,
                        auto const &consider)
{
    auto const maxCost = std::numeric_limits<Cost>::max();

    // Only evaluate distinct combinations of unit costs and routing profile.
    std::vector<std::tuple<Cost, Cost, size_t>> profiles;
    for (auto const &vehType : data.vehicleTypes())
        profiles.emplace_back(vehType.unitDistanceCost,
                              vehType.unitDurationCost,
                              vehType.profile);

    std::ranges::sort(profiles);
    profiles.erase(std::ranges::unique(profiles).begin(), profiles.end());

    auto const arcCost = [&](auto const &from, auto const &to)
    {
        auto const available = to.twLate - from.twEarly;
        if (from.serviceDuration > available)
            return maxCost;

        auto best = maxCost;
        for (auto const &[distCost, durCost, profile] : profiles)
        {
            auto const distance
                = data.distanceMatrix(profile)(from.location, to.location);
            auto const duration
                = data.durationMatrix(profile)(from.location, to.location);
            if (distance >= MAX_VALUE || duration >= MAX_VALUE
                || duration > available - from.serviceDuration)
                continue;

            auto const serviceAndTravel = from.serviceDuration + duration;
            auto const wait
                = std::max(serviceAndTravel, to.twEarly - from.twLate)
                  - serviceAndTravel;
            auto const cost
                = distCost * static_cast<Cost>(distance)
                  + durCost * static_cast<Cost>(duration + wait)
                  + Cost(params.weightWaitTime * static_cast<double>(wait));
            best = std::min(best, cost);
        }

        return best;
    };

    auto const arcs = [&](auto const &from, auto const &to)
    { return std::array{arcCost(from, to), arcCost(to, from)}; };

    // Visit each pair once, in column blocks for cache locality.
    auto const &clients = data.clients();
    auto const &shipments = data.shipments();
    auto const numRequests = clients.size() + shipments.size();
    for (size_t block = 0; block < numRequests; block += BLOCK_SIZE)
    {
        auto const end = std::min(block + BLOCK_SIZE, numRequests);
        for (size_t first = 0; first < end; ++first)
            for (size_t second = std::max(block, first + 1); second < end;
                 ++second)
                evaluatePair(clients, shipments, first, second, arcs, consider);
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
    std::vector<std::vector<Candidate>> prox(numRequests);
    if (numRequests < 2)
        return prox;

    // Exclude the request itself and, for shipments, its delivery.
    auto const numTargets = numRequests + numShipments;
    auto const numNeighbours
        = std::min(params.numNeighbours, numTargets - (numShipments ? 2 : 1));
    for (auto &row : prox)
        row.reserve(numNeighbours + 1);

    auto const maxCost = std::numeric_limits<Cost>::max();
    Candidate const empty{maxCost, 0, numTargets};
    auto const coverDirections
        = params.symmetricProximity && numNeighbours >= 2;
    std::vector<std::pair<Candidate, Candidate>> bestByDirection(
        coverDirections ? numRequests : 0, {empty, empty});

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

        auto &neighbours = prox[row];
        auto const full = neighbours.size() == numNeighbours;
        if (full && candidate >= neighbours.back())
            return;

        auto const pos = std::ranges::lower_bound(neighbours, candidate);

        // Each row sees clients first, in index order. Other members of
        // the same group at this cost must precede the insertion point.
        if (target < clients.size() && clients[target].group)
        {
            auto prev = pos;
            while (prev != neighbours.begin() && (--prev)->cost == cost)
                if (clients[prev->target].group == clients[target].group)
                    return;
        }

        neighbours.insert(pos, candidate);
        if (full)
            neighbours.pop_back();
    };

    computeProximities(data, params, consider);

    // The closer direction is already in the row. Reserve a slot for the
    // other if the cutoff or a group tie displaced it.
    for (size_t request = 0; request < bestByDirection.size(); ++request)
    {
        auto &row = prox[request];
        auto const &[outgoing, incoming] = bestByDirection[request];
        auto const &required = std::max(outgoing, incoming);
        if (required == empty || std::ranges::binary_search(row, required))
            continue;

        if (row.size() == numNeighbours)
            row.pop_back();
        row.insert(std::ranges::lower_bound(row, required), required);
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
    auto const prox = selectCandidates(data, params);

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
        auto const &row = prox[request];
        auto &neighbourhood = neighbours[activities[request]];
        neighbourhood.reserve(row.size());
        for (auto const &candidate : row)
            neighbourhood.push_back(activities[candidate.target]);
    }

    return neighbours;
}
