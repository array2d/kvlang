import argparse
import csv
import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path
from statistics import median

DIRECTORY = Path(__file__).resolve().parent
ROOT = DIRECTORY.parents[1]
sys.path.insert(0, str(ROOT))

from tutorial.webserver.test import PROGRAM, ROUTES, compile_routes, prepare, service, verify_routes


def positive(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return number


def setup(directory, lua):
    for executable, source in (("load", "load/main.go"), ("service", "service.go")):
        subprocess.run(["go", "build", "-o", directory / executable, DIRECTORY / source], check=True)
    interpreter = f"shm://{directory}/interpreter"
    compiled = f"shm://{directory}/compiled"
    prepare(interpreter)
    prepare(compiled)
    compile_routes(compiled)
    return {
        "kvlang": [PROGRAM, "run", interpreter, "/lib/webserver/serve"],
        "v9": [PROGRAM, "run", compiled, "/lib/webserver/serve"],
        "lua": [lua, DIRECTORY / "service.lua"],
        "go": [directory / "service"],
    }


def measure(directory, name, arguments, operation, connections, options):
    finite = name in ("kvlang", "v9")
    total = len(ROUTES) + options.requests + connections * options.warmup
    with service([*arguments, str(total)] if finite else arguments, finite=finite) as port:
        verify_routes(port)
        result = subprocess.run([directory / "load", "-port", str(port), "-operation", operation,
                                 "-connections", str(connections), "-requests", str(options.requests),
                                 "-warmup", str(options.warmup)], check=True, text=True, stdout=subprocess.PIPE,
                                timeout=max(60, options.requests // 10))
        return result.stdout.strip().split(",")


def main():
    parser = argparse.ArgumentParser(description="Check and measure the four loopback HTTP/1.1 services")
    parser.add_argument("--requests", type=positive, default=5000)
    parser.add_argument("--warmup", type=positive, default=20, help="requests per connection before timing")
    parser.add_argument("--connections", type=positive, nargs="+", default=[1, 16])
    parser.add_argument("--repetitions", type=positive, default=3)
    parser.add_argument("--output", type=Path)
    options = parser.parse_args()
    if options.requests < max(options.connections):
        parser.error("at least one timed request per connection is required")
    if not __debug__:
        parser.error("response validation requires Python assertions")
    prefix = ROOT / "build/benchmark-web"
    lua = prefix / "bin/lua"
    os.environ["LUA_PATH_5_4"] = f"{prefix}/share/lua/5.4/?.lua;{prefix}/share/lua/5.4/?/init.lua"
    os.environ["LUA_CPATH_5_4"] = f"{prefix}/lib/lua/5.4/?.so"
    print(platform.platform(), file=sys.stderr)
    subprocess.run(["go", "version"], stdout=sys.stderr, check=True)
    print("Go service: GOMAXPROCS=1, SetMaxThreads=8", file=sys.stderr)
    subprocess.run([lua, "-v", "-e", 'print("lua-http", require("http.version").version)'], stdout=sys.stderr, check=True)
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        services = setup(directory, lua)
        samples = {}
        names = list(services)
        for repetition in range(options.repetitions):
            for connections in sorted(set(options.connections)):
                for operation in ("health", "echo"):
                    for name in names:
                        result = measure(directory, name, services[name], operation, connections, options)
                        samples.setdefault((connections, operation, name), []).append(result)
                    names = names[1:] + names[:1]
            names = names[1:] + names[:1]
            print(f"Verified repetition {repetition + 1}/{options.repetitions}", file=sys.stderr)
    rows = []
    for (connections, operation, name), results in sorted(samples.items()):
        _, throughput, middle, high, tail = (median(map(float, column)) for column in zip(*results))
        print(f"{operation:6s} {connections:3d} {name:7s} {throughput:10.2f} requests/s "
              f"p50={middle:.3f} p95={high:.3f} p99={tail:.3f} us", file=sys.stderr)
        for repetition, result in enumerate(results, 1):
            rows.append([connections, operation, name, repetition, options.requests, options.warmup, *result])
    output = options.output.open("w", newline="") if options.output else sys.stdout
    writer = csv.writer(output, lineterminator="\n")
    writer.writerow(["connections", "operation", "service", "repetition", "requests", "warmup_per_connection",
                     "seconds", "requests_per_second", "p50_microseconds", "p95_microseconds", "p99_microseconds"])
    writer.writerows(rows)
    if options.output:
        output.close()


if __name__ == "__main__":
    main()
