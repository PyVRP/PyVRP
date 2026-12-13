import numpy as np
import pytest
from numpy.testing import assert_, assert_equal, assert_raises

from pyvrp import (
    Activity,
    Client,
    Depot,
    Location,
    MutuallyExclusiveGroup,
    ProblemData,
    Shipment,
    VehicleType,
)
from pyvrp.constants import MAX_VALUE
from pyvrp.search import NeighbourhoodParams, compute_neighbours

_INT_MAX = np.iinfo(np.int64).max


def test_neighbourhood_params_raises_for_empty_neighbourhoods():
    """
    Test that ``NeighbourhoodParams`` raises for empty neighbourhoods.
    """
    with assert_raises(ValueError):
        NeighbourhoodParams(num_neighbours=0)


# fmt: off
@pytest.mark.parametrize(
    (
        "weight_wait_time",
        "num_neighbours",
        "symmetric_proximity",
        "idx_check",
        "expected_neighbours_check",
    ),
    [
        (20, 10, True, 1,
         {0, 2, 3, 4, 5, 6, 7, 44, 45, 99}),
        # From original C++ implementation
        (18, 34, True, 0,
         {1, 2, 3, 4, 5, 6, 7, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 52,
          53, 54, 59, 60, 67, 68, 69, 72, 77, 78, 80, 87, 89, 97, 99}),
        (18, 34, True, 98,
         {8, 9, 10, 11, 12, 13, 14, 15, 19, 21, 23, 46, 51, 52, 54, 55, 56, 57,
          58, 59, 63, 64, 65, 68, 73, 79, 81, 82, 85, 86, 87, 89, 90, 97}),
    ],
)
# fmt: on
def test_compute_neighbours(
    rc208,
    weight_wait_time: int,
    num_neighbours: int,
    symmetric_proximity: bool,
    idx_check: int,
    expected_neighbours_check: set[int],
):
    """
    Tests ``compute_neighbours`` on several well-understood cases.
    """
    params = NeighbourhoodParams(
        weight_wait_time,
        num_neighbours,
        symmetric_proximity,
    )
    neighbours = compute_neighbours(rc208, params)

    assert_equal(len(neighbours), rc208.num_clients)

    # We compare sets because the expected data (from the old C++
    # implementation) sorts by client ID (ascending), not proximity.
    activity = Activity(f"C{idx_check}")
    assert_equal(
        set(act.idx for act in neighbours[activity]),
        expected_neighbours_check,
    )

    for neighb in neighbours.values():
        assert_equal(len(neighb), num_neighbours)


def test_neighbours_are_sorted_by_proximity(small_cvrp):
    """
    Tests that the neighbourhood lists sort by their proximity: closest first.
    """
    params = NeighbourhoodParams(0, small_cvrp.num_clients)
    neighbours = compute_neighbours(small_cvrp, params)
    clients = range(small_cvrp.num_clients)

    # Only consider client location distances; depots do not factor into the
    # neighbourhoods.
    distances = small_cvrp.distance_matrix(profile=0)
    distances = distances[small_cvrp.num_depots:, small_cvrp.num_depots:]

    for client in clients:
        # Proximity is completely based on distance. We break ties by index
        # (using stable sort). The test below checks that this is the same as
        # what comes out of the granular neighbourhood calculation.
        valid = np.array([other for other in clients if other != client])
        dists = distances[client, valid]
        by_proximity = valid[np.argsort(dists, kind="stable")]
        as_activities = [Activity(f"C{idx}") for idx in by_proximity]
        assert_equal(as_activities, neighbours[Activity(f"C{client}")])


def test_more_neighbours_than_instance_size(rc208):
    """
    Tests that a value for ``num_neighbours`` larger than the number of clients
    in the instance results in neighbourhoods of maximum size.
    """
    params = NeighbourhoodParams(num_neighbours=rc208.num_clients)
    neighbours = compute_neighbours(rc208, params)

    for neighb in neighbours.values():
        assert_equal(len(neighb), rc208.num_clients - 1)


def test_missing_arcs_and_one_way_pairs():
    """
    Either direction admits a pair, but prizes cannot promote missing arcs.
    """
    distances = np.full((5, 5), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[2, 1] = 1
    distances[1, 3] = distances[3, 1] = 10
    durations = distances.copy()
    distances[1, 2] = MAX_VALUE
    distances[:4, 4] = MAX_VALUE
    durations[4, :4] = MAX_VALUE
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(5)],
        clients=[
            Client(1),
            Client(2),
            Client(3),
            Client(4, prize=2 * MAX_VALUE),
        ],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[durations],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1))
    assert_equal(neighbours[Activity("C0")], [Activity("C1")])
    assert_equal(neighbours[Activity("C1")], [Activity("C0")])


def test_missing_direction_adds_only_one_neighbour():
    """
    Add only the best connection in a direction that is completely missing.
    """
    distances = np.full((7, 7), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2:] = MAX_VALUE
    distances[1, 2:4] = [100, 200]
    distances[2:, 1] = [MAX_VALUE, MAX_VALUE, 1, 2, 3]
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(7)],
        clients=[Client(idx) for idx in range(1, 7)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 3))
    assert_equal(
        neighbours[Activity("C0")],
        [Activity("C3"), Activity("C4"), Activity("C1")],
    )


def test_proximity_with_large_durations(small_cvrp):
    """
    Tests that proximity handles overflow in arrival and underflow in waiting.
    """
    # Between clients, the old calculation computed 0 - _INT_MAX - duration,
    # which underflows even with duration below the missing-arc sentinel.
    # Actual waiting is zero.
    durations = np.full_like(small_cvrp.duration_matrix(0), MAX_VALUE - 1)
    np.fill_diagonal(durations, 0)

    # C0 can only start service at _INT_MAX and C1 needs _INT_MAX to finish
    # service. Any positive travel time puts their next arrival out of range.
    clients = small_cvrp.clients()
    clients[0] = Client(clients[0].location, [0], tw_early=_INT_MAX)
    clients[1] = Client(clients[1].location, [0], service_duration=_INT_MAX)

    data = small_cvrp.replace(clients=clients, duration_matrices=[durations])
    params = NeighbourhoodParams(2, 1, symmetric_proximity=False)

    # With zero waiting and no duration costs, other clients still choose
    # their closest neighbour by distance, just as in the original instance.
    expected = compute_neighbours(small_cvrp, params)

    expected[Activity("C0")] = []
    expected[Activity("C1")] = []
    assert_equal(compute_neighbours(data, params), expected)


def test_proximity_with_prizes(prize_collecting):
    """
    Tests that prizes factor into the neighbourhood structure, and offset
    travel costs somewhat.
    """
    params = NeighbourhoodParams(0, num_neighbours=10)
    neighbours = compute_neighbours(prize_collecting, params)

    # We compare the number of times clients C19 and C35 are in other clients'
    # neighbourhoods. Client 19 is at location (57, 58), client 35 at (63, 69).
    # They're fairly close to each other, in one corner of the plane. The
    # biggest difference is in prizes: client 19 has a prize of 33, whereas
    # client 35 only yields 8. As a consequence, 35 should be in many fewer
    # neighbourhoods than 19.
    count_19 = sum(Activity("C19") in n for n in neighbours.values())
    count_35 = sum(Activity("C35") in n for n in neighbours.values())
    assert_(count_19 > count_35)


def test_candidate_prize_after_symmetric_proximity():
    """
    The candidate's prize offsets proximity without leaking the source prize.
    """
    distances = np.full((4, 4), 1_000, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2], distances[2, 1] = 50, 60
    distances[1, 3] = 55
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(4)],
        clients=[Client(1, prize=100), Client(2), Client(3, prize=10)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1))
    assert_equal(neighbours[Activity("C0")], [Activity("C2")])


def test_client_and_shipment_neighbours_use_full_shipment_prize():
    """
    Both kinds of row use the full shipment prize for a delivery candidate.
    """
    distances = np.full((7, 7), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    for source in [1, 4]:  # client and source shipment's delivery
        distances[source, 2] = distances[2, source] = 2
        distances[source, 6] = distances[6, source] = 8
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(7)],
        clients=[Client(1), Client(2)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[Shipment(3, 4), Shipment(5, 6, prize=7)],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1))
    assert_equal(neighbours[Activity("C0")], [Activity("U1")])
    assert_equal(neighbours[Activity("L0")], [Activity("U1")])


def test_high_prize_clients_are_not_crowded_out_by_shipments():
    """
    Many colocated low-prize shipments must leave room for valuable clients.
    """
    distances = np.array([[0, 1, 1], [1, 0, 10], [1, 10, 0]])
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(3)],
        clients=[Client(1, prize=10_000), Client(2, prize=10_000)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[Shipment(1, 1, prize=1) for _ in range(30)],
    )
    neighbours = compute_neighbours(data)
    assert_equal(len(neighbours[Activity("C0")]), 50)
    assert_equal(neighbours[Activity("C0")][0], Activity("C1"))
    assert_equal(
        neighbours[Activity("L0")][:2], [Activity("C0"), Activity("C1")]
    )


def test_prizes_preserve_group_exclusions():
    """
    Even the largest prize must not promote a same-group candidate.
    """
    distances = np.full((4, 4), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(4)],
        clients=[
            Client(1, group=0, required=False),
            Client(2, group=0, prize=np.finfo(float).max, required=False),
            Client(3),
        ],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        groups=[MutuallyExclusiveGroup([0, 1])],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1))
    assert_equal(neighbours[Activity("C0")], [Activity("C2")])


def test_proximity_with_mutually_exclusive_groups(
    ok_small_mutually_exclusive_groups,
):
    """
    Tests that equally close members of a group share one neighbour slot
    and that each member's own neighbours are outside the group.
    """
    data = ok_small_mutually_exclusive_groups
    distances = data.distance_matrix(0).copy()
    distances[4, 1:4] = [1, 1, 2]  # C3 to group members C0, C1, and C2
    data = data.replace(distance_matrices=[distances])

    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 2))
    assert_equal(neighbours[Activity("C3")], [Activity("C0"), Activity("C2")])
    for client in data.group(0).clients:
        assert_equal(neighbours[Activity(f"C{client}")], [Activity("C3")])


def test_group_ties_preserve_both_directions(
    ok_small_mutually_exclusive_groups,
):
    """
    Tests that tied group members can represent opposite travel directions.
    """
    data = ok_small_mutually_exclusive_groups
    distances = data.distance_matrix(0).copy()
    distances[4, 1:4] = [1, MAX_VALUE, 2]  # C3 can reach C0 and C2
    distances[1:4, 4] = [MAX_VALUE, 1, MAX_VALUE]  # only C1 can reach C3
    data = data.replace(distance_matrices=[distances])

    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 2))
    assert_equal(neighbours[Activity("C3")], [Activity("C0"), Activity("C1")])


def test_different_routing_costs(ok_small):
    """
    High-level smoke test that checks that the granular neighbourhood takes
    into account the unit distance and duration costs of different vehicle
    types.
    """
    rng = np.random.default_rng(seed=42)
    new_dur = rng.integers(0, 1_000, size=(5, 5))
    np.fill_diagonal(new_dur, 0)

    # Because the OkSmall instance has the same distance and duration matrices,
    # it is hard to make this test work. So we first introduce a new duration
    # matrix.
    new_data = ok_small.replace(duration_matrices=[new_dur])
    new_neighbours = compute_neighbours(new_data)

    # Now we also add vehicle types with different cost profiles: the first
    # vehicle type is like the original and cares only about distance, whereas
    # the second type aims to minimise route duration. This should result in a
    # different neighbourhood structure.
    orig_type = ok_small.vehicle_type(0)
    different_cost_data = new_data.replace(
        vehicle_types=[
            orig_type.replace(unit_distance_cost=1, unit_duration_cost=0),
            orig_type.replace(unit_distance_cost=0, unit_duration_cost=1),
        ],
    )
    different_cost_neighbours = compute_neighbours(different_cost_data)
    assert_(different_cost_neighbours != new_neighbours)


def test_multiple_routing_profiles(ok_small):
    """
    Tests the granular neighbourhood selects the right profiles in the
    proximity calculation when working with multiple routing profiles.
    """
    huge_mat = np.where(np.eye(ok_small.num_locations), 0, 10_000)
    data = ok_small.replace(
        vehicle_types=[
            VehicleType(1, capacity=[10], profile=1),
            *ok_small.vehicle_types(),
        ],
        distance_matrices=[huge_mat, *ok_small.distance_matrices()],
        duration_matrices=[huge_mat, *ok_small.duration_matrices()],
    )

    # The new routing profile has huge distances and durations, but the
    # original profile and vehicles are still available. The neighbourhood
    # computation should recognise this and use the best profile for
    # neighbourhood computations, resulting in the same neighbourhood as with
    # the original (unchanged) data.
    assert_equal(compute_neighbours(data), compute_neighbours(ok_small))


def test_zero_clients_or_shipments():
    """
    Tests that the neighbourhood for an instance with zero clients and
    shipments is empty.
    """
    data = ProblemData(
        locations=[Location(0, 0)],
        clients=[],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[np.zeros((1, 1), dtype=int)],
        duration_matrices=[np.zeros((1, 1), dtype=int)],
        shipments=[],
    )

    assert_equal(compute_neighbours(data), {})


def test_shipments_exclude_either_activity_in_neighbourhood(small_shipments):
    """
    Tests that shipments exclude their own activities from the neighbourhood.
    """
    neighbours = compute_neighbours(small_shipments)

    for shipment in range(small_shipments.num_shipments):
        delivery = Activity(f"U{shipment}")
        assert_(delivery not in neighbours)  # only includes pickup activities

        pickup = Activity(f"L{shipment}")
        neighbourhood = neighbours[pickup]
        assert_(pickup not in neighbourhood)  # cannot be in own neighbourhood
        assert_(delivery not in neighbourhood)  # nor can delivery

        # The neighbourhood contains pickup and delivery activities for each
        # shipment, but excludes its own.
        assert_equal(len(neighbourhood), 2 * small_shipments.num_shipments - 2)


@pytest.mark.parametrize(
    ("symmetric_proximity", "expected"),
    [
        (False, Activity("C0")),
        (True, Activity("C1")),
    ],
)
def test_shipment_proximity_uses_pickup_and_delivery(
    symmetric_proximity: bool, expected: Activity
):
    """
    Tests that shipment proximity considers both pickup and delivery.
    """
    distances = np.full((5, 5), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[3, 1] = 10  # pickup -> C0
    distances[2, 4] = 1  # C1 -> delivery

    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(5)],
        clients=[Client(1), Client(2)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[Shipment(3, 4)],
    )

    params = NeighbourhoodParams(
        0,
        num_neighbours=1,
        symmetric_proximity=symmetric_proximity,
    )

    # C1 to U0 is close, but that only matters with symmetric proximities
    # because otherwise the arc is not considered for L0's neighbourhood.
    neighbours = compute_neighbours(data, params)
    assert_equal(neighbours[Activity("L0")], [expected])
    assert_equal(neighbours[Activity("C1")], [Activity("U0")])


def test_mixed_client_shipments(small_shipments):
    """
    Tests the neighbourhood of a small instance with mixed clients and
    shipments.
    """
    # Create a mixed instance, with clients and shipments.
    clients = [Client(2, delivery=[0]), Client(5, delivery=[1])]
    data = small_shipments.replace(clients=clients)
    assert_equal(data.num_clients, 2)
    assert_equal(data.num_shipments, 4)

    neighbours = compute_neighbours(data)
    assert_equal(len(neighbours), 6)  # for each client and shipment pickup

    # We should have neighbours for both clients and shipments.
    assert_(Activity("C0") in neighbours)
    assert_(Activity("L0") in neighbours)

    # The shipment is at location 2, which is also where the first shipment's
    # pickup happens. So, L0 should be the first entry in C0's neighbourhood,
    # and vice versa.
    assert_equal(neighbours[Activity("C0")][0], Activity("L0"))
    assert_equal(neighbours[Activity("L0")][0], Activity("C0"))

    # Each shipment can have two clients and six other shipment activities as
    # neighbours. Client neighbourhoods use the same size limit.
    for neighbourhood in neighbours.values():
        assert_equal(len(neighbourhood), 8)


def test_one_client_and_one_shipment_have_neighbours(small_shipments):
    """
    Tests that a mixed instance with one client and one shipment have non-empty
    neighbourhoods.
    """
    data = small_shipments.replace(
        clients=[Client(2, delivery=[0])],
        shipments=[small_shipments.shipment(0)],
    )

    neighbours = compute_neighbours(data)
    assert_equal(len(neighbours[Activity("C0")]), 1)
    assert_equal(len(neighbours[Activity("L0")]), 1)


def test_shipment_proximity_breaks_shared_hub_ties(small_shipments):
    """
    Tests that the distance between the other endpoints breaks a shared-hub
    tie. L1, L2, and U3 all share the depot with L0. Their other endpoints are
    6332, 2941, and 447 away from shipment 0's delivery, respectively.
    """
    endpoints = [(0, 3), (0, 1), (0, 7), (8, 0)]
    shipments = [Shipment(*pair, amount=[1]) for pair in endpoints]
    data = small_shipments.replace(shipments=shipments)
    params = NeighbourhoodParams(num_neighbours=2)
    neighbours = compute_neighbours(data, params)
    assert_equal(neighbours[Activity("L0")], [Activity("U3"), Activity("L2")])


def test_shipment_tie_uses_remaining_endpoints(small_shipments):
    """
    Tests that shipments tied at their closest endpoints are ranked by the
    connection between their remaining endpoints, in either direction.
    """
    distances = np.full_like(small_shipments.distance_matrix(0), 100)
    np.fill_diagonal(distances, 0)
    distances[:2, 2:6] = [[1, 5, 1, 8], [5, 20, 8, 30]]
    distances[5, 1] = 12

    data = small_shipments.replace(
        shipments=[Shipment(loc, loc + 1, amount=[1]) for loc in (0, 2, 4)],
        distance_matrices=[distances],
        duration_matrices=[distances],
    )
    params = NeighbourhoodParams(num_neighbours=1, symmetric_proximity=False)
    neighbours = compute_neighbours(data, params)

    # Both pickups cost 1 from L0. The deliveries cost 20 and 12 to connect.
    # Minimising the sum would choose L1 via the two crossed arcs of cost 5.
    assert_equal(neighbours[Activity("L0")], [Activity("L2")])
