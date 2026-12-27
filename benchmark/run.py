#!/usr/bin/env python3
import argparse
import csv
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent
KVLANG_ROOT = ROOT.parent
CASES_DIR = ROOT / "cases"
RESULTS_DIR = ROOT / "results"
BENCH_RE = re.compile(r"__bench_ns:\s*(\d+)")
INPUT_RE = re.compile(r"__bench_input:\s*(.+)")
KERNELS = sorted((KVLANG_ROOT / "rwkernel").rglob("_*.c"))
LAYOUT = KVLANG_ROOT / "bin/kvlanglayout"
COMPILER = KVLANG_ROOT / "bin/v9"
MODES = ("kvlang_interpreted", "kvlang_fused", "c", "rust", "python")
EXT = {"c": ".c", "rust": ".rs", "python": ".py"}


SWEEP = {
    "iops":          [500, 1000, 2000],
    "prime_sieve":   [50, 75, 100],
    "fib":           [8, 9, 10],
    "nqueens":       [4, 5, 6],
    "quicksort":     [32, 64, 128],
    "binary_search": [16, 32, 64],
    "binary_trees":  [4, 5, 6],
    "hash_table":    [50, 100, 200],
    "matmul":        [4, 6, 8],
    "k_nucleotide":  [3, 5, 8],
}
HARNESS_REV = 6
FIELDS = ["timestamp", "version", "commit", "cpu", "case", "input", "samples",
          *(mode + "_ns" for mode in MODES), "v9_artifacts",
          "python_ver", "rust_ver", "c_ver", "native_opt", "valid", "harness_rev"]


def sh(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, check=True)


def git_version():
    v = sh(["git", "-C", str(KVLANG_ROOT), "describe", "--tags", "--always",
            "--dirty"]).stdout.strip() or "unknown"
    c = sh(["git", "-C", str(KVLANG_ROOT), "rev-parse", "--short",
            "HEAD"]).stdout.strip() or "unknown"
    return v, c


def git_tag():
    return sh(["git", "-C", str(KVLANG_ROOT), "describe", "--tags",
               "--abbrev=0"]).stdout.strip() or "v0"


def tool_versions():
    """python / rust / c 工具链版本，随 csv 落盘——基线也会随工具升级而变。"""
    py = platform.python_version()
    rm = re.search(r"rustc (\S+)", sh(["rustc", "--version"]).stdout)
    g = sh(["gcc", "--version"]).stdout.splitlines()
    gm = re.search(r"(\d+\.\d+\.\d+)", g[0]) if g else None
    return py, (rm.group(1) if rm else "unknown"), (gm.group(1) if gm else "unknown")


def cpu_model():
    """CPU 型号——跨机对比的前提。"""
    if sys.platform == "darwin":
        return sh(["sysctl", "-n", "machdep.cpu.brand_string"]).stdout.strip()
    try:
        for ln in Path("/proc/cpuinfo").read_text().splitlines():
            if ln.startswith("model name"):
                return ln.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or "unknown"


def parse(out):
    times, inputs, output = [], [], []
    for line in out.splitlines():
        if match := BENCH_RE.fullmatch(line):
            times.append(int(match[1]))
        elif match := INPUT_RE.fullmatch(line):
            inputs.append(match[1])
        else:
            output.append(line)
    if len(times) != 1 or len(inputs) > 1 or not any(output):
        raise RuntimeError(f"invalid benchmark output {out!r}")
    return times[0], inputs[0] if inputs else None, "\n".join(output)


NATIVE_OPT = "gcc -O1 / rustc opt-level=1 / cpython"


def normalize_source(source):
    inplace = {}
    def bind(match):
        name, inputs, outputs = match.groups()
        reads = inputs.split(", ")
        writes = [slot.split(":")[0] for slot in outputs.split(", ")]
        pairs = [(i, writes.index(key)) for i, key in enumerate(reads) if key in writes]
        if not pairs:
            return match[0]
        if inplace.setdefault(name, pairs) != pairs:
            raise ValueError(f"inconsistent inplace arguments for {name}")
        return name + "(" + ", ".join(key for key in reads if key not in writes) + ") -> (" + outputs + ")"
    source = re.sub(r"(?m)(?<=\t)(\w+)\(([\w, ]+)\) -> \(([\w,: ]+)\)", bind, source)
    declarations = source.split("rwfunc ")
    for index in range(1, len(declarations)):
        signature, body = declarations[index].split("{", 1)
        for name in re.findall(r"(?<=[( ])int64 #(\w+)", signature):
            body = re.sub(r"\b" + name + r"\b", "*" + name, body)
        signature = re.sub(r"(?<=[( ])int64 #", "*int64 #", signature)
        name, slots = signature.split("(", 1)
        if name in inplace:
            inputs, outputs = slots.split(") -> (")
            reads, writes = inputs.split(", "), outputs.rstrip(") ").split(", ")
            for read, write in reversed(inplace[name]):
                old = reads.pop(read).split("#")[1]
                new = writes[write].split("#")[1]
                body = re.sub(r"\*" + old + r"\b", "*" + new, body)
                writes[write] = "inplace " + writes[write]
            signature = name + "(" + ", ".join(reads) + ") -> (" + ", ".join(writes) + ") "
        declarations[index] = signature + "{" + body
    return "def ".join(declarations)


def execute(*command, timeout, source=None, env=None):
    result = subprocess.run(command, text=True, input=source, timeout=timeout, env=env, capture_output=True)
    if result.returncode:
        raise RuntimeError(f"{Path(command[0]).name} exit {result.returncode}\n{result.stderr.strip()}")
    return result.stdout


def prepare_kvlang(source, directory, mode, args):
    connection = f"shm://{directory}/{mode}"
    execute(LAYOUT, "rwkernel", connection, "clang", *KERNELS, timeout=args.timeout)
    execute(LAYOUT, "/dev/stdin", connection, source=source, timeout=args.timeout)
    artifacts = []
    if mode == "kvlang_fused":
        artifacts = execute(COMPILER, "compile", connection, "/lib/", "--rwfunc-only",
                            timeout=args.timeout).splitlines()
        if not artifacts:
            raise RuntimeError("v9 did not publish any rwfunc or region")
    return lambda: execute(args.kvlang_bin, "run", connection, "/lib/test", timeout=args.timeout), artifacts


def run_native(lang, case_dir, directory, scale, timeout):
    source = case_dir / (case_dir.name + EXT[lang])
    if lang == "python":
        command = [sys.executable, source]
    else:
        compiler = ["rustc", "-C", "opt-level=1"] if lang == "rust" else ["gcc", "-O1"]
        command = [directory / lang]
        execute(*compiler, "-o", *command, source, timeout=timeout)
    env = {**os.environ, "BENCH_SCALE": str(scale)}
    return lambda: execute(*command, timeout=timeout, env=env)


def bench_case(case_dir, args, scale):
    source = normalize_source((case_dir / (case_dir.name + ".kv")).read_text()).replace("__SCALE__", str(scale))
    with tempfile.TemporaryDirectory(prefix="bench-") as directory:
        fused, artifacts = prepare_kvlang(source, directory, "kvlang_fused", args)
        if args.check_fusion:
            print(case_dir.name, scale, *artifacts)
            return
        interpreted, _ = prepare_kvlang(source, directory, "kvlang_interpreted", args)
        runners = {"kvlang_interpreted": interpreted, "kvlang_fused": fused}
        for lang in EXT:
            runners[lang] = run_native(lang, case_dir, Path(directory), scale, args.timeout)
        samples = {mode: [parse(run()) for _ in range(args.repeat)] for mode, run in runners.items()}
        _, case_input, expected = samples["kvlang_interpreted"][0]
        if not case_input:
            raise RuntimeError("missing __bench_input")
        for mode, results in samples.items():
            for _, label, output in results:
                if output != expected or (mode not in EXT and label != case_input):
                    raise RuntimeError(f"{mode} returned {(label, output)!r}, expected {case_input} {expected!r}")
        best = {mode: min(row[0] for row in results) for mode, results in samples.items()}
        return best, case_input, len(artifacts)


def fmt_ns(ns):
    if ns >= 1e9:
        return f"{ns/1e9:.3f}s"
    if ns >= 1e6:
        return f"{ns/1e6:.3f}ms"
    if ns >= 1e3:
        return f"{ns/1e3:.3f}µs"
    return f"{ns}ns"


HEADERS = ("interpreted", "v9-auto", "C", "Rust", "Python")


def print_header():
    print(f"{'case':<14}{'input':<16}" + "".join(f"{h:>13}" for h in HEADERS) + "  artifacts  valid")


def print_row(name, inp, best, artifacts):
    cells = "".join(f"{fmt_ns(best[mode]):>13}" for mode in MODES)
    print(f"{name:<14}{inp:<16}{cells}  {artifacts:>9}  True")


def show_history():
    files = sorted(RESULTS_DIR.glob("results-*.csv"))
    if not files:
        print("无历史（results/ 无快照）")
        return
    rows = []
    for fp in files:
        with fp.open() as f:
            rows.extend(r for r in csv.DictReader(f) if r.get("version"))
    if not rows:
        print("results/ 快照为空")
        return
    w = max(len(r["version"]) for r in rows) + 1
    iw = max([len(r.get("input", "") or "-") for r in rows] + [5]) + 1
    columns = (*MODES, "kvlang_shm", "kvlang_fs", "kvlang_redis")
    headers = (*HEADERS, "old-shm", "old-fs", "old-redis")
    print(f"{'version':<{w}}{'case':<14}{'input':<{iw}}" + "".join(f"{h:>13}" for h in headers) + "  valid")
    for row in sorted(rows, key=lambda row: row["timestamp"], reverse=True):
        values = [row.get(key + "_ns") for key in columns]
        cells = "".join(f"{fmt_ns(int(v)) if v and v != '-' else '-':>13}" for v in values)
        print(f"{row['version']:<{w}}{row['case']:<14}{row.get('input') or '-':<{iw}}{cells}  {row['valid']}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--filter", default="", help="只跑名字含此串的 case")
    ap.add_argument("--repeat", type=int, default=3, help="每列采样次数，取 min")
    ap.add_argument("--prepare", type=Path, help="在指定目录生成当前语法的用例")
    ap.add_argument("--kvlang-bin", default=str(KVLANG_ROOT / "bin" / "kvlang"))
    ap.add_argument("--timeout", type=int, default=300)
    ap.add_argument("--no-write", action="store_true", help="不写快照")
    ap.add_argument("--show", action="store_true", help="汇总历史后退出")
    ap.add_argument("--check-fusion", action="store_true", help="逐个规模列出 v9 自动发布的读写码，不计时")
    args = ap.parse_args()

    if args.show:
        show_history()
        return
    if args.prepare:
        cases = shutil.copytree(CASES_DIR, args.prepare / "cases")
        for source in cases.glob("*/*.kv"):
            source.write_text(normalize_source(source.read_text()))
        return
    if args.repeat < 1:
        ap.error("--repeat must be positive")
    cases = sorted(d for d in CASES_DIR.iterdir() if d.is_dir() and args.filter in d.name)
    if not cases:
        ap.error("无匹配 case")
    if args.check_fusion:
        for case in cases:
            for scale in SWEEP[case.name]:
                bench_case(case, args, scale)
        return

    version, commit = git_version()
    py_ver, rust_ver, c_ver = tool_versions()
    cpu = cpu_model()
    now = datetime.now(timezone.utc)
    ts = now.strftime("%Y-%m-%dT%H:%M:%SZ")
    print(f"version={version} commit={commit} cpu=[{cpu}] "
          f"harness_rev={HARNESS_REV}\n"
          f"python={py_ver} rust={rust_ver} gcc={c_ver} opt=[{NATIVE_OPT}] "
          f"repeat={args.repeat}\n")
    print_header()
    rows = []
    for cd in cases:
        for scale in SWEEP[cd.name]:
            try:
                best, cinp, artifacts = bench_case(cd, args, scale)
            except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
                print(f"{cd.name} {scale} failed: {error}", file=sys.stderr)
                return 1
            print_row(cd.name, cinp, best, artifacts)
            rows.append({
                "timestamp": ts, "version": version, "commit": commit,
                "cpu": cpu, "case": cd.name, "input": cinp,
                "samples": args.repeat,
                **{mode + "_ns": best[mode] for mode in MODES}, "v9_artifacts": artifacts,
                "python_ver": py_ver, "rust_ver": rust_ver, "c_ver": c_ver,
                "native_opt": NATIVE_OPT, "valid": True,
                "harness_rev": HARNESS_REV,
            })

    if args.no_write:
        return 0
    RESULTS_DIR.mkdir(exist_ok=True)
    fname = f"results-{git_tag()}-{now.strftime('%Y%m%dT%H%M%SZ')}.csv"
    out_path = RESULTS_DIR / fname
    with out_path.open("w", newline="") as f:
        wr = csv.DictWriter(f, fieldnames=FIELDS)
        wr.writeheader()
        wr.writerows(rows)
    print(f"\n→ 写入 {len(rows)} 行到 {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
