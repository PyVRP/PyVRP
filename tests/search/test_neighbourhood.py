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


@pytest.mark.parametrize("missing_matrix", ["distance", "duration"])
@pytest.mark.parametrize("symmetric", [False, True])
def test_symmetric_proximity_includes_one_way_pairs(missing_matrix, symmetric):
    """
    A one-way arc admits the pair, including moves that use the reverse order.
    """
    distances = np.full((4, 4), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[2, 1] = 1
    distances[1, 3] = distances[3, 1] = 10
    durations = distances.copy()
    matrix = distances if missing_matrix == "distance" else durations
    matrix[1, 2] = MAX_VALUE
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(4)],
        clients=[Client(1), Client(2), Client(3)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[durations],
    )
    params = NeighbourhoodParams(0, 1, symmetric_proximity=symmetric)
    neighbours = compute_neighbours(data, params)
    expected = "C1" if symmetric else "C2"
    assert_equal(neighbours[Activity("C0")], [Activity(expected)])
    assert_equal(neighbours[Activity("C1")], [Activity("C0")])


@pytest.mark.parametrize("use_other_profile", [False, True])
@pytest.mark.parametrize("symmetric", [False, True])
def test_symmetric_proximity_used_profiles(use_other_profile, symmetric):
    """
    A one-way pair in another profile is considered only if it is used.
    """
    distances = np.full((4, 4), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2] = distances[2, 1] = MAX_VALUE
    distances[1, 3] = distances[3, 1] = 10
    other_distances = distances.copy()
    other_distances[1, 2] = 1
    vehicles = [VehicleType(profile=0)]
    if use_other_profile:
        vehicles.append(VehicleType(profile=1))
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(4)],
        clients=[Client(1), Client(2), Client(3)],
        depots=[Depot(0)],
        vehicle_types=vehicles,
        distance_matrices=[distances, other_distances],
        duration_matrices=[distances, other_distances],
    )
    params = NeighbourhoodParams(0, 1, symmetric_proximity=symmetric)
    neighbours = compute_neighbours(data, params)
    expected = "C1" if use_other_profile else "C2"
    assert_equal(neighbours[Activity("C0")], [Activity(expected)])
    reverse = "C0" if symmetric and use_other_profile else "C2"
    assert_equal(neighbours[Activity("C1")], [Activity(reverse)])


@pytest.mark.parametrize("symmetric", [False, True])
def test_symmetric_proximity_one_way_client_shipment_arc(symmetric):
    """
    A pickup's reverse arc makes it useful as a move candidate.
    """
    distances = np.full((6, 6), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2] = MAX_VALUE
    distances[2, 1] = 1
    distances[1, 4] = distances[4, 1] = 10
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(6)],
        clients=[Client(1)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[Shipment(2, 3), Shipment(4, 5)],
    )
    params = NeighbourhoodParams(0, 1, symmetric_proximity=symmetric)
    neighbours = compute_neighbours(data, params)
    expected = "L0" if symmetric else "L1"
    assert_equal(neighbours[Activity("C0")], [Activity(expected)])


@pytest.mark.parametrize("symmetric", [False, True])
def test_symmetric_proximity_one_way_shipment_shipment_arcs(symmetric):
    """
    Either source step can make a one-way shipment pair useful.
    """
    distances = np.full((5, 5), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    for source in [1, 2]:
        distances[source, 3] = MAX_VALUE
        distances[3, source] = 1
        distances[source, 4] = distances[4, source] = 10
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(5)],
        clients=[],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[Shipment(1, 2), Shipment(3, 4)],
    )
    params = NeighbourhoodParams(0, 1, symmetric_proximity=symmetric)
    neighbours = compute_neighbours(data, params)
    expected = "L1" if symmetric else "U1"
    assert_equal(neighbours[Activity("L0")], [Activity(expected)])


@pytest.mark.parametrize("missing_matrix", ["distance", "duration"])
@pytest.mark.parametrize("symmetric", [False, True])
def test_missing_pair_cannot_be_promoted_by_prize(missing_matrix, symmetric):
    """
    A large prize must not promote a pair with both directions missing.
    """
    distances = np.full((4, 4), 10, dtype=int)
    np.fill_diagonal(distances, 0)
    durations = distances.copy()
    matrix = distances if missing_matrix == "distance" else durations
    matrix[1, 2] = matrix[2, 1] = MAX_VALUE
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(4)],
        clients=[Client(1), Client(2, prize=2 * MAX_VALUE), Client(3)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[durations],
    )
    params = NeighbourhoodParams(0, 1, symmetric_proximity=symmetric)
    neighbours = compute_neighbours(data, params)
    assert_equal(neighbours[Activity("C0")], [Activity("C2")])


@pytest.mark.parametrize("incoming", [False, True])
@pytest.mark.parametrize("present", [False, True])
def test_missing_direction_adds_only_one_neighbour(incoming, present):
    """
    Add only the best connection in a direction that is completely missing.
    """
    distances = np.full((7, 7), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2:] = MAX_VALUE
    distances[1, 2:4] = [0 if present else 100, 200]
    distances[2:, 1] = [MAX_VALUE, MAX_VALUE, 1, 2, 3]
    if incoming:
        distances = distances.T.copy()
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(7)],
        clients=[Client(idx) for idx in range(1, 7)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 3))
    expected = ["C1", "C3", "C4"] if present else ["C3", "C4", "C1"]
    assert_equal(neighbours[Activity("C0")], [Activity(v) for v in expected])


def test_proximity_with_large_durations(small_cvrp):
    """
    Tests that proximity handles overflow in arrival and underflow in waiting.
    """
    # Between clients, the old calculation computed 0 - _INT_MAX - duration,
    # which underflows even with duration below the missing-arc sentinel.
    # Actual waiting is zero.
    durations = np.full_like(small_cvrp.duration_matrix(0), MAX_VALUE - 1)
    np.fill_diagonal(durations, 0)

    # C0's earliest arrival anywhere is at _INT_MAX + MAX_VALUE - 1: that's
    # infeasible and overflows.
    clients = small_cvrp.clients()
    clients[0] = Client(clients[0].location, [0], tw_early=_INT_MAX)

    data = small_cvrp.replace(clients=clients, duration_matrices=[durations])
    params = NeighbourhoodParams(2, 1, symmetric_proximity=False)

    # With zero waiting and no duration costs, other clients still choose
    # their closest neighbour by distance, just as in the original instance.
    expected = compute_neighbours(small_cvrp, params)

    # All outgoing arcs from C0 tie in cost, so C1 wins by index.
    expected[Activity("C0")] = [Activity("C1")]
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


@pytest.mark.parametrize("symmetric", [False, True])
@pytest.mark.parametrize(("prize", "expected"), [(0, "C1"), (10, "C2")])
def test_candidate_prize_after_symmetric_proximity(symmetric, prize, expected):
    """
    The candidate's prize offsets proximity without leaking the source prize.
    """
    distances = np.full((4, 4), 1_000, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2], distances[2, 1] = 50, 60
    distances[1, 3] = 55
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(4)],
        clients=[Client(1, prize=100), Client(2), Client(3, prize=prize)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1, symmetric))
    assert_equal(neighbours[Activity("C0")], [Activity(expected)])


@pytest.mark.parametrize("step", ["L", "U"])
@pytest.mark.parametrize(("prize", "preferred"), [(5, False), (7, True)])
def test_client_neighbours_use_full_shipment_prize(step, prize, preferred):
    """
    Either shipment endpoint receives the full shipment prize, exactly once.
    """
    distances = np.full((5, 5), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    distances[1, 2] = distances[2, 1] = 2
    location = 3 if step == "L" else 4
    distances[1, location] = distances[location, 1] = 8
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(5)],
        clients=[Client(1), Client(2)],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[Shipment(3, 4, prize=prize)],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1))
    expected = f"{step}0" if preferred else "C1"
    assert_equal(neighbours[Activity("C0")], [Activity(expected)])


@pytest.mark.parametrize("source_location", [1, 2])
@pytest.mark.parametrize("step", ["L", "U"])
@pytest.mark.parametrize(("prize", "preferred"), [(5, False), (7, True)])
def test_shipment_neighbours_use_candidate_prize(
    source_location, step, prize, preferred
):
    """
    Shipment rows use either source step and subtract the target's prize once.
    """
    distances = np.full((7, 7), 100, dtype=int)
    np.fill_diagonal(distances, 0)
    location = 3 if step == "L" else 4
    distances[source_location, location] = 8
    distances[location, source_location] = 8
    distances[1, 5] = distances[5, 1] = 2
    data = ProblemData(
        locations=[Location(idx, 0) for idx in range(7)],
        clients=[],
        depots=[Depot(0)],
        vehicle_types=[VehicleType()],
        distance_matrices=[distances],
        duration_matrices=[distances],
        shipments=[
            Shipment(1, 2, prize=200),
            Shipment(3, 4, prize=prize),
            Shipment(5, 6),
        ],
    )
    neighbours = compute_neighbours(data, NeighbourhoodParams(0, 1))
    expected = f"{step}1" if preferred else "L2"
    assert_equal(neighbours[Activity("L0")], [Activity(expected)])
    reverse = "L0" if source_location == 1 else "U0"
    assert_equal(neighbours[Activity("L1")], [Activity(reverse)])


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
    Tests that clients that are a member of a mutually exclusive group are not
    in each other's neighbourhood.
    """
    params = NeighbourhoodParams(0, num_neighbours=1)
    neighbours = compute_neighbours(ok_small_mutually_exclusive_groups, params)

    group = ok_small_mutually_exclusive_groups.group(0)
    members = group.clients
    for client in members:
        act = Activity(f"C{client}")
        assert_(
            all(Activity(f"C{other}") not in neighbours[act]
            for other in members)
        )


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
