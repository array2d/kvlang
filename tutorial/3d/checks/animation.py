import struct

from tutorial.support.commands import PROGRAM, command, compile_functions, layout, register
from tutorial.support.kvspace import read


def check_skeleton(store):
    command(PROGRAM, "run", store, "/lib/dance/record")
    command(PROGRAM, "call", store, "/lib/dance/perform", "--write=/dancer/", "--write=/automaton/")
    paths = [f"/{name}/{key}" for name in ("dancer", "automaton") for key in ("coordinates", "rotations")]
    poses = read(store, *paths)
    turn = 0.5 ** 0.5
    rotation = (0.0, 0.0, turn, turn)
    expected = (
        (0.25, 0, 1, 0.25, 1, 1, 0.25, 1.5, 1),
        rotation * 3,
        (0.5, 0, 2, 0.5, 0, 2.3, 0.5, 1.5, 2, 0.5, 2.3, 2),
        rotation * 2 + (-turn, turn, 0.0, 0.0) + rotation,
    )
    for path, data, reference in zip(paths, poses, expected):
        actual = struct.unpack(f"{len(reference)}d", data)
        assert all(abs(a - b) < 1e-12 for a, b in zip(actual, reference)), (path, actual)
    printout = command(PROGRAM, "run", store, "/lib/dance/compare").stdout
    assert printout == b"dancer 0.25 1.50 1.00\nautomaton 0.50 2.30 2.00\n", printout
    positions = command(PROGRAM, "run", store, "/lib/keyframes/run").stdout
    samples = [tuple(map(float, line.split())) for line in positions.splitlines()]
    assert samples == [(1, 1, 0, 0), (61 / 60, 1, 2, 0), (2, 2, 2, 0), (0, 0, 0, 0)], samples
    return poses


def check_motion_contract(store):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def seek([2,3,4]float64 /movement/turn) -> () {
    dance/dancer() -> (character/:skeleton/Topology/)
    dance/turn(character/, 1.5, /movement/turn) -> (finish/:skeleton/Pose/)
    dance/turn(character/, 0.0, /movement/turn) -> (start/:skeleton/Pose/)
    _assert(finish/coordinates[6] == -1.0 && start/coordinates[6] == 1.5)
}
def expired([2,3,4]float64 /movement/turn) -> () {
    dance/dancer() -> (character/:skeleton/Topology/)
    dance/turn(character/, 2.0, /movement/turn) -> (past/:skeleton/Pose/)
}
def reversedtime() -> () {
    keys:[4,4]float64 = [0.0, 0.0, 0.0, 0.0, 2.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 3.0, 0.0, 0.0, 0.0]
    animation/validatepath(keys)
}
def triplecut() -> () {
    keys:[4,4]float64 = [0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0]
    animation/validatepath(keys)
}
def cyclic() -> () {
    parents:[]int64 = [-1, 1]
    offsets:[]float64 = [0.0, 0.0, 1.0, 0.0, 0.0, 1.0]
    rotations:[]float64 = [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0]
    joints:[]int64 = [0, 1]
    skeleton/bind(parents, offsets, rotations, joints) -> (invalid/:skeleton/Topology/)
}
""")
    command(PROGRAM, "run", store, "/lib/seek")
    for name in ("expired", "cyclic", "reversedtime", "triplecut"):
        result = command(PROGRAM, "run", store, f"/lib/{name}", failure=True)
        assert b"assert" in result.stderr, result.stderr


def verify(store, temporary, options):
    register(store, "print", "animation/skeleton", "animation/trajectory")
    layout(store, "tutorial/3d/animation", "skeleton", "trajectory")
    poses = check_skeleton(store)
    check_motion_contract(store)
    compile_functions(store, "skeleton/_forward")
    assert poses == check_skeleton(store)
    print("PASS independent skeleton topologies, joint mapping, reverse seek and v9 parity")
