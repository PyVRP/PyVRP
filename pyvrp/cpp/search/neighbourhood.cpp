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
class Neighbourhood
{
    // Keep candidates trivially copyable so vector insertions can use memmove.
    struct Candidate
    {
        Cost cost = std::numeric_limits<Cost>::max();
        Cost tieBreak = 0;
        size_t target = 0;

        auto operator<=>(Candidate const &) const = default;
    };

    ProblemData const &data_;
    NeighbourhoodParams const &params_;
    std::vector<std::tuple<Cost, Cost, size_t>> profiles_;

    static std::array<Cost, 2> closestCosts(std::array<Cost, 2> firstArc,
                                            std::array<Cost, 2> secondArc);

    std::array<Cost, 2> arcs(auto const &first, auto const &second) const;

    void evaluate(size_t first, size_t second, auto const &consider) const;

    std::vector<std::vector<Candidate>> select() const;

public:
    Neighbourhood(ProblemData const &data, NeighbourhoodParams const &params);

    std::unordered_map<Activity, std::vector<Activity>> neighbours() const;
};

std::array<Cost, 2> Neighbourhood::closestCosts(std::array<Cost, 2> firstArc,
                                                std::array<Cost, 2> secondArc)
{
    auto const [firstOut, firstIn] = firstArc;
    auto const [secondOut, secondIn] = secondArc;
    return {std::min(firstOut, secondOut), std::min(firstIn, secondIn)};
}

std::array<Cost, 2> Neighbourhood::arcs(auto const &first,
                                        auto const &second) const
{
    auto const arcCost = [this](auto const &from, auto const &to)
    {
        auto const available = to.twLate - from.twEarly;
        if (from.serviceDuration > available)
            return std::numeric_limits<Cost>::max();

        auto const maxTravel = available - from.serviceDuration;
        auto const gap = to.twEarly - from.twLate;
        auto best = std::numeric_limits<Cost>::max();
        for (auto const &[distCost, durCost, profile] : profiles_)
        {
            auto const duration
                = data_.durationMatrix(profile)(from.location, to.location);
            if (duration > maxTravel || duration >= MAX_VALUE)
                continue;

            auto const distance
                = data_.distanceMatrix(profile)(from.location, to.location);
            if (distance >= MAX_VALUE)
                continue;

            auto const elapsed = from.serviceDuration + duration;
            auto const wait = std::max(gap, elapsed) - elapsed;
            auto const cost
                = distCost * static_cast<Cost>(distance)
                  + durCost * static_cast<Cost>(duration + wait)
                  + Cost(params_.weightWaitTime * static_cast<double>(wait));
            best = std::min(best, cost);
        }

        return best;
    };

    return {arcCost(first, second), arcCost(second, first)};
}

void Neighbourhood::evaluate(size_t first,
                             size_t second,
                             auto const &consider) const
{
    auto const numClients = data_.numClients();

    // Clients come first. A shipment's request index is its pickup index.
    if (second < numClients)
    {
        auto const &from = data_.client(first);
        auto const &to = data_.client(second);
        if (from.group && from.group == to.group)
            return;  // mutually exclusive

        auto const [out, in] = arcs(from, to);
        consider(first, second, {out, in});
        consider(second, first, {in, out});
        return;
    }

    auto const numShipments = data_.numShipments();
    auto const &to = data_.shipment(second - numClients);
    auto const delivery2 = second + numShipments;
    if (first < numClients)
    {
        auto const &from = data_.client(first);
        auto const pickupCosts = arcs(from, to.pickup);
        auto const deliveryCosts = arcs(from, to.delivery);
        auto const [out, in] = closestCosts(pickupCosts, deliveryCosts);

        consider(first, second, pickupCosts);
        consider(first, delivery2, deliveryCosts);
        consider(second, first, {in, out});
        return;
    }

    auto const &from = data_.shipment(first - numClients);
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

    consider(first, second, toPickup2, tieBreak);
    consider(first, delivery2, toDelivery2, tieBreak);
    consider(second, first, {toPickup1, fromPickup1}, tieBreak);
    consider(second, delivery1, {toDelivery1, fromDelivery1}, tieBreak);
}

std::vector<std::vector<Neighbourhood::Candidate>> Neighbourhood::select() const
{
    auto const &clients = data_.clients();
    auto const &shipments = data_.shipments();
    auto const numRequests = clients.size() + shipments.size();
    std::vector<std::vector<Candidate>> prox(numRequests);
    if (numRequests < 2)
        return prox;

    // Exclude the request itself and, for shipments, its delivery.
    auto const numTargets = numRequests + shipments.size();
    auto const numNeighbours = std::min(
        params_.numNeighbours, numTargets - (shipments.empty() ? 1 : 2));
    for (auto &row : prox)
        row.reserve(numNeighbours + 1);

    std::vector<std::pair<Candidate, Candidate>> bestByDirection(
        numNeighbours >= 2 ? numRequests : 0);

    auto const consider = [&](size_t row,
                              size_t target,
                              std::array<Cost, 2> arcCosts,
                              Cost tieBreak = 0)
    {
        auto const [out, in] = arcCosts;
        auto cost = std::min(out, in);
        if (cost == std::numeric_limits<Cost>::max())
            return;

        // Deliveries share their pickup's prize.
        auto const request
            = target < numRequests ? target : target - shipments.size();
        cost -= request < clients.size()
                    ? clients[request].prize
                    : shipments[request - clients.size()].prize;
        Candidate const candidate{cost, tieBreak, target};

        if (!bestByDirection.empty())
        {
            auto &[outgoing, incoming] = bestByDirection[row];
            if (candidate < outgoing && out != std::numeric_limits<Cost>::max())
                outgoing = candidate;
            if (candidate < incoming && in != std::numeric_limits<Cost>::max())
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

    // Visit each pair once, in column blocks for cache locality.
    for (size_t block = 0; block < numRequests; block += BLOCK_SIZE)
    {
        auto const end = std::min(block + BLOCK_SIZE, numRequests);
        for (size_t first = 0; first < end; ++first)
            for (size_t second = std::max(block, first + 1); second < end;
                 ++second)
                evaluate(first, second, consider);
    }

    // The closer direction is already in the row. Reserve a slot for the
    // other if the cutoff or a group tie displaced it.
    for (size_t request = 0; request < bestByDirection.size(); ++request)
    {
        auto &row = prox[request];
        auto const &[outgoing, incoming] = bestByDirection[request];
        auto const &required = std::max(outgoing, incoming);
        if (required.cost == std::numeric_limits<Cost>::max()
            || std::ranges::binary_search(row, required))
            continue;

        if (row.size() == numNeighbours)
            row.pop_back();
        row.insert(std::ranges::lower_bound(row, required), required);
    }

    return prox;
}

Neighbourhood::Neighbourhood(ProblemData const &data,
                             NeighbourhoodParams const &params)
    : data_(data), params_(params)
{
    // Evaluate each combination of unit costs and profile once.
    for (auto const &vehType : data.vehicleTypes())
        profiles_.emplace_back(vehType.unitDistanceCost,
                               vehType.unitDurationCost,
                               vehType.profile);

    std::ranges::sort(profiles_);
    profiles_.erase(std::ranges::unique(profiles_).begin(), profiles_.end());
}

std::unordered_map<Activity, std::vector<Activity>>
Neighbourhood::neighbours() const
{
    auto const prox = select();
    auto const numClients = data_.numClients();
    auto const numShipments = data_.numShipments();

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
}  // namespace

NeighbourhoodParams::NeighbourhoodParams(double weightWaitTime,
                                         size_t numNeighbours)
    : weightWaitTime(weightWaitTime), numNeighbours(numNeighbours)
{
    if (numNeighbours == 0)
        throw std::invalid_argument("num_neighbours == 0 not understood.");
}

std::unordered_map<Activity, std::vector<Activity>>
pyvrp::search::computeNeighbours(ProblemData const &data,
                                 NeighbourhoodParams const &params)
{
    auto const neighbourhood = Neighbourhood(data, params);
    return neighbourhood.neighbours();
}
