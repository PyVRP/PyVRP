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
    using ArcCosts = std::array<Cost, 2>;  // (incoming, outgoing)

    struct Candidate
    {
        Cost cost = std::numeric_limits<Cost>::max();
        Cost tieBreak = 0;
        size_t target = 0;

        auto operator<=>(Candidate const &) const = default;
    };

    ProblemData const &data_;
    NeighbourhoodParams const &params_;

    // Cost profiles (of each vehicle type) are evaluated only once.
    std::vector<std::tuple<Cost, Cost, size_t>> profiles_;

    // Returns the lower of the two costs in each direction.
    static ArcCosts closest(ArcCosts first, ArcCosts second);

    // Finds the cheapest feasible arc in each direction across profiles.
    ArcCosts arcs(auto const &first, auto const &second) const;

    // Passes candidate neighbours for both requests to consider().
    void evaluate(size_t first, size_t second, auto const &consider) const;

    // Selects and ranks each request's neighbours by proximity.
    std::vector<std::vector<Candidate>> select() const;

public:
    Neighbourhood(ProblemData const &data, NeighbourhoodParams const &params);

    std::unordered_map<Activity, std::vector<Activity>> neighbours() const;
};

Neighbourhood::ArcCosts Neighbourhood::closest(ArcCosts first, ArcCosts second)
{
    auto const [in1, out1] = first;
    auto const [in2, out2] = second;
    return {std::min(in1, in2), std::min(out1, out2)};
}

Neighbourhood::ArcCosts Neighbourhood::arcs(auto const &first,
                                            auto const &second) const
{
    auto const arcCost = [this](auto const &from, auto const &to)
    {
        auto best = std::numeric_limits<Cost>::max();
        auto const available = to.twLate - from.twEarly;
        if (from.serviceDuration > available)
            return best;

        auto const maxTravel = available - from.serviceDuration;
        auto const gap = to.twEarly - from.twLate;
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
            auto const travel = distCost * static_cast<Cost>(distance)
                                + durCost * static_cast<Cost>(duration);

            // Long waits between time windows can hide nearby activities.
            // Limit the extra penalty, keeping the full cost of waiting.
            auto const penalty
                = Cost(params_.weightWaitTime * static_cast<double>(wait));
            auto const cost = travel + durCost * static_cast<Cost>(wait)
                              + std::min(travel, penalty);
            best = std::min(best, cost);
        }

        return best;
    };

    return {arcCost(second, first), arcCost(first, second)};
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

        auto const costs = arcs(from, to);
        consider(first, second, costs);
        consider(second, first, costs);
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

        consider(first, second, pickupCosts);
        consider(first, delivery2, deliveryCosts);
        consider(second, first, closest(pickupCosts, deliveryCosts));
        return;
    }

    auto const &from = data_.shipment(first - numClients);
    auto const delivery1 = first + numShipments;
    auto const pickups = arcs(from.pickup, to.pickup);
    auto const pickupDelivery = arcs(from.pickup, to.delivery);
    auto const deliveryPickup = arcs(from.delivery, to.pickup);
    auto const deliveries = arcs(from.delivery, to.delivery);

    // Break ties by the cheaper of the two ways to match both endpoints.
    // Each matching costs as much as its more expensive connection.
    auto const direct
        = std::max(std::ranges::min(pickups), std::ranges::min(deliveries));
    auto const crossed = std::max(std::ranges::min(pickupDelivery),
                                  std::ranges::min(deliveryPickup));
    auto const tieBreak = std::min(direct, crossed);

    consider(first, second, closest(pickups, deliveryPickup), tieBreak);
    consider(first, delivery2, closest(pickupDelivery, deliveries), tieBreak);
    consider(second, first, closest(pickups, pickupDelivery), tieBreak);
    consider(second, delivery1, closest(deliveryPickup, deliveries), tieBreak);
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

    std::vector<std::array<Candidate, 2>> bestByDirection(
        numNeighbours >= 2 ? numRequests : 0);

    auto const consider
        = [&](size_t row, size_t target, ArcCosts arcCosts, Cost tieBreak = 0)
    {
        auto cost = std::ranges::min(arcCosts);
        if (cost == std::numeric_limits<Cost>::max())
            return;

        // A delivery belongs to the same request as its pickup.
        auto const request
            = target < numRequests ? target : target - shipments.size();
        cost -= request < clients.size()
                    ? clients[request].prize
                    : shipments[request - clients.size()].prize;
        Candidate const candidate{cost, tieBreak, target};

        if (!bestByDirection.empty())
        {
            // The higher-indexed request sees the arcs in reverse.
            if (row > request)
                std::ranges::reverse(arcCosts);

            auto &best = bestByDirection[row];
            for (size_t direction = 0; direction < best.size(); ++direction)
                if (candidate < best[direction]
                    && arcCosts[direction] != std::numeric_limits<Cost>::max())
                    best[direction] = candidate;
        }

        auto &neighbours = prox[row];
        auto const full = neighbours.size() == numNeighbours;
        if (full && candidate >= neighbours.back())
            return;

        // Clients are considered before any shipment endpoints.
        if (target < clients.size() && clients[target].group)
            for (auto const &other : neighbours)
                if (other.cost == cost
                    && clients[other.target].group == clients[target].group)
                    return;

        auto const pos = std::ranges::lower_bound(neighbours, candidate);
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
        auto const required = std::ranges::max(bestByDirection[request]);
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

    for (size_t idx = 0; idx != prox.size(); ++idx)
    {
        auto &neighbourhood = neighbours[activities[idx]];
        neighbourhood.reserve(prox[idx].size());

        for (auto const &candidate : prox[idx])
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
