#include "SearchSpace.h"

#include <cassert>
#include <sstream>
#include <stdexcept>
#include <utility>

using pyvrp::Activity;
using pyvrp::search::Route;
using pyvrp::search::SearchSpace;

SearchSpace::SearchSpace(ProblemData const &data, Neighbours neighbours)
    : promising_(data.numClients() + data.numShipments())
{
    activityOrder_.reserve(data.numClients() + data.numShipments());
    for (size_t idx = 0; idx != data.numClients(); ++idx)
        activityOrder_.emplace_back(Activity::ActivityType::CLIENT, idx);
    for (size_t idx = 0; idx != data.numShipments(); ++idx)
        activityOrder_.emplace_back(Activity::ActivityType::PICKUP, idx);

    setNeighbours(std::move(neighbours));

    size_t offset = 0;
    for (size_t vehType = 0; vehType != data.numVehicleTypes(); vehType++)
    {
        vehTypeOrder_.emplace_back(vehType, offset);
        offset += data.vehicleType(vehType).numAvailable;
    }
}

void SearchSpace::setNeighbours(Neighbours neighbours)
{
    if (neighbours.size() != activityOrder_.size())
        throw std::runtime_error("Neighbourhood dimensions do not match.");

    for (auto const &activity : activityOrder_)
        if (!neighbours.contains(activity))
        {
            std::ostringstream msg;
            msg << "Missing neighbourhood for " << activity << ".";
            throw std::runtime_error(msg.str());
        }

    for (auto const &[activity, neighbourhood] : neighbours)
    {
        for (auto const &neighbour : neighbourhood)
        {
            auto const key = neighbour.isDelivery()
                                 ? Activity(Activity::ActivityType::PICKUP,
                                            neighbour.idx())
                                 : neighbour;

            if (!neighbours.contains(key))
            {
                std::ostringstream msg;
                msg << "Invalid neighbour " << neighbour << " of " << activity
                    << ".";
                throw std::runtime_error(msg.str());
            }
        }

        auto const beginPos = neighbourhood.begin();
        auto const endPos = neighbourhood.end();

        auto const pred = [&](auto const &item) { return item == activity; };

        if (std::any_of(beginPos, endPos, pred))
        {
            std::ostringstream msg;
            msg << "Neighbourhood of " << activity << " contains itself.";
            throw std::runtime_error(msg.str());
        }
    }

    neighbours_.swap(neighbours);
}

SearchSpace::Neighbours const &SearchSpace::neighbours() const
{
    return neighbours_;
}

std::vector<Activity> const &
SearchSpace::neighboursOf(Activity const &activity) const
{
    return neighbours_.at(activity);
}

bool SearchSpace::isPromising(Activity const &activity) const
{
    assert(activity.isClient() || activity.isShipment());
    return activity.isClient()
               ? promising_[activity.idx()]
               : promising_[promising_.size() - activity.idx() - 1];
}

void SearchSpace::markPromising(Activity const &activity)
{
    assert(activity.isClient() || activity.isShipment());
    if (activity.isClient())
        promising_[activity.idx()] = true;
    else
        promising_[promising_.size() - activity.idx() - 1] = true;
}

void SearchSpace::markPromising(Route::Node const *node)
{
    assert(node->route());

    if (node->isClient() || node->isShipment())
        markPromising(node->activity());

    if (!node->isStartDepot() && (p(node)->isClient() || p(node)->isShipment()))
        markPromising(p(node)->activity());

    if (!node->isEndDepot() && (n(node)->isClient() || n(node)->isShipment()))
        markPromising(n(node)->activity());
}

void SearchSpace::markAllPromising() { promising_.set(); }

void SearchSpace::unmarkAllPromising() { promising_.reset(); }

std::vector<Activity> const &SearchSpace::activityOrder() const
{
    return activityOrder_;
}

std::vector<std::pair<size_t, size_t>> const &SearchSpace::vehTypeOrder() const
{
    return vehTypeOrder_;
}

void SearchSpace::shuffle(RandomNumberGenerator &rng)
{
    rng.shuffle(activityOrder_.begin(), activityOrder_.end());
    rng.shuffle(vehTypeOrder_.begin(), vehTypeOrder_.end());
}
