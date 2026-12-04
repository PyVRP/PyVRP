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
 *     Number of activities in each granular neighbourhood. This parameter
 *     determines the size of the overall neighbourhood.
 * symmetric_proximity
 *     Whether to use the minimum proximity of either direction for a pair
 *     of activities. Arcs with distance or duration at least
 *     :const:`~pyvrp.constants.MAX_VALUE` in a routing profile are excluded.
 *     A usable arc in either direction can make the pair useful for moves.
 *     Candidate prizes are subtracted afterwards, so the final scores can
 *     differ by direction even when proximity is symmetric.
 *     With at least two neighbours, a missing incoming or outgoing connection
 *     is supplied by replacing the worst neighbour with the best candidate
 *     in that direction, when available. The neighbourhood size is unchanged.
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
 * The candidate activity's prize is subtracted from its proximity. Both steps
 * of a shipment use the shipment's prize.
 */
std::unordered_map<Activity, std::vector<Activity>>
computeNeighbours(ProblemData const &data, NeighbourhoodParams const &params);
}  // namespace pyvrp::search

#endif  // PYVRP_SEARCH_NEIGHBOURHOOD_H
