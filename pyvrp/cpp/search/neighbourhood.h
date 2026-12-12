#ifndef PYVRP_SEARCH_NEIGHBOURHOOD_H
#define PYVRP_SEARCH_NEIGHBOURHOOD_H

#include "Activity.h"
#include "ProblemData.h"

#include <unordered_map>
#include <vector>

namespace pyvrp::search
{
/**
 * NeighbourhoodParams(
 *    weight_wait_time: float = 0.2,
 *    num_neighbours: int = 50,
 *    symmetric_proximity: bool = True,
 * )
 *
 * Configuration for calculating a granular neighbourhood.
 *
 * Parameters
 * ----------
 * weight_wait_time
 *     Penalty weight given to the minimum wait time aspect of the proximity
 *     calculation. A large wait time indicates the clients are far apart
 *     in duration/time.
 * num_neighbours
 *     Maximum number of activities in each granular neighbourhood. A row can
 *     be shorter when there are fewer reachable activities or members of a
 *     mutually exclusive group tie in proximity.
 * symmetric_proximity
 *     Whether to use the cheaper of the incoming and outgoing connections
 *     when ranking a neighbour. Directed proximity uses the outgoing
 *     connection. In both modes, ties between shipments are broken by matching
 *     their closest endpoints in either direction and comparing the connection
 *     between the remaining endpoints. A connection is feasible when its
 *     distance and duration in a routing profile are below
 *     :const:`~pyvrp.constants.MAX_VALUE` and the time windows permit travel.
 *
 * Raises
 * ------
 * ValueError
 *     When ``num_neighbours`` is not strictly positive.
 */
struct NeighbourhoodParams
{
    double const weightWaitTime;
    size_t const numNeighbours;
    bool const symmetricProximity;

    NeighbourhoodParams(double weightWaitTime = 0.2,
                        size_t numNeighbours = 50,
                        bool symmetricProximity = true);

    bool operator==(NeighbourhoodParams const &other) const = default;
};

/**
 * Computes neighbours defining the neighbourhood for a problem instance.
 */
std::unordered_map<Activity, std::vector<Activity>>
computeNeighbours(ProblemData const &data, NeighbourhoodParams const &params);
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_NEIGHBOURHOOD_H
