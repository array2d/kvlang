#!/usr/bin/env python3
"""kvlang tutorial test — 从 .kv 文件 # 期望输出 头注释自动生成测试。

运行依赖（macOS）：
  - `kvspace` CLI 必须在 PATH：共享后端每用例前由它清空；
  - DYLD_LIBRARY_PATH 需含 kvspace 前缀的 lib 与 lib/kvspace，以及本仓 bin/。
缺任何一项都会以明确错误中止，而不是在未清理的后端上继续跑。
"""

from __future__ import annotations

import argparse
import csv
import itertools
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

RED, GREEN, YELLOW, NC = "\033[0;31m", "\033[0;32m", "\033[1;33m", "\033[0m"
ROOT = Path(__file__).resolve().parent.parent
KV = str(ROOT / "kvlang")
# 被测二进制的路径走 **argv**（`--layout-bin=` / `--term-bin=`），不走环境变量：
# 环境变量是隐式输入，不进命令行也不进日志（G12）。这里的默认值是本仓产物路径，
# 不是外部配置。
LAYOUT_BIN = str(ROOT / "bin" / "kvlanglayout")
TERM_BIN = str(ROOT / "bin" / "kvlang")
# 单用例运行超时（秒）。走 argv 的 `--case-timeout=`，不走环境变量（G12）。
CASE_TIMEOUT = 120
# DSN 无默认值：没给 `--kvspace=` 就报错退出。曾经这里缺省 redis，单库化后
# `libkvspace` 只服务 shm://，那个默认值根本连不上，却要等用的时候才炸。
_C_DSN = ""
FAIL_CSV = (ROOT / "tutorial" / "test_failures.csv").resolve()
BENCH_CSV = (ROOT / "tutorial" / "benchmark.csv").resolve()
MODULE = sys.modules[__name__]

# DSN 由 argv 的 `--kvspace=` 决定（见 _C_DSN），这里**不读环境变量**。
_KV_ENV = {**os.environ}

# shm/fs 后端每用例一个独立文件，见 _case_dsn。
_BACKEND_TMP = None
_CASE_SEQ = itertools.count()
_LAST_BACKEND = None


def _drop_backend(dsn: str) -> None:
    """删掉某个后端 DSN 对应的私有文件（只用于本进程自己造的那些）。

    P1a 控制面独立 store：shm/fs 的控制 store 是 `<dsn>.isa`，一并清理。"""
    path = dsn.split("://", 1)[1]
    if dsn.startswith("shm://"):
        for base in (path, path + ".isa"):
            for suf in ("", ".sbo.data", ".sbo.head"):
                try:
                    os.unlink(base + suf)
                except OSError:
                    pass
    else:
        shutil.rmtree(path, ignore_errors=True)
        shutil.rmtree(path + ".isa", ignore_errors=True)


def _case_dsn() -> str:
    """每个用例一个独立的后端文件。

    原实现是在共享路径上 unlink/rmtree 清空。若此时仍有残留进程 mmap 着该文件
    （上一用例的 kvlanglayout 未完全退出、或并发的另一轮测试），内核要等映射
    撤销、映射持有者又在等锁，进程会卡在不可中断等待（ps 的 U 态），kill -9
    无效、只能重启。

    改为各用例写自己的文件：进入新用例时清掉**上一个用例的**（它的进程此时
    已退出，删它安全），既不碰别人的文件，磁盘也只驻留一份。
    """
    global _LAST_BACKEND
    if _BACKEND_TMP is None:
        return _C_DSN
    if _LAST_BACKEND:
        _drop_backend(_LAST_BACKEND)
        _LAST_BACKEND = None
    n = next(_CASE_SEQ)
    # 只有 shm（G17：durable 的 fs/redis/s3 不在测试面出现，也不留分支）。
    dsn = f"shm://{_BACKEND_TMP.name}/{n}.shm"
    _LAST_BACKEND = dsn
    return dsn


def discover(root: Path) -> list[Path]:
    return sorted(root.rglob("*.kv"))


def parse_expects(f: Path) -> list[str]:
    """从 .kv 文件头提取 // 期望输出，支持行内与块两种形态。

    行内： // 期望输出: a, b
    块：   // 期望输出:
           //   a
           //   b
    行尾的「（说明）」只在其前面还有内容时才剥离，避免把 `(())` 这类输出本身删掉。
    """
    tail_note = re.compile(r"(?<=\S)\s+\([^()]*\)\s*$")
    pats = []
    in_block = False
    with open(f) as fh:
        for line in fh:
            line = line.rstrip("\n")
            if line.startswith("// 期望输出") or line.startswith("// Expected output"):
                prefix = "// 期望输出" if line.startswith("// 期望输出") else "// Expected output"
                inline = line[len(prefix) :].lstrip()
                if inline.startswith(":"):
                    inline = inline[1:].strip()
                if inline:
                    for part in inline.split(","):
                        p = tail_note.sub("", part.strip()).strip()
                        if p:
                            pats.append(p)
                    continue
                in_block = True
                continue
            if in_block:
                if line.startswith("//   ") or line.startswith("// \t"):
                    p = tail_note.sub("", line[3:].strip()).strip()
                    if p:
                        pats.append(p)
                elif not line.startswith("//"):
                    break
    return pats


def _needs_skip(f: Path) -> bool:
    """文件头含 // extern 或 // wip 标记 = 不参与自动测试（外部 rwkernelext / 待实现特性）。"""
    with open(f) as fh:
        for line in fh:
            if line.startswith("// extern") or line.startswith("// wip"):
                return True
            if line and not line.startswith("//"):
                return False
    return False


def _flush_backend() -> None:
    """清空共享后端。失败必须中止：未清理会让后续用例在脏状态上跑。"""
    try:
        r = subprocess.run(
            ["kvspace", "clear"],
            capture_output=True, text=True, timeout=60,
            env={**os.environ, "KVSPACE": _C_DSN},
        )
    except FileNotFoundError:
        raise SystemExit(
            "kvspace CLI not found in PATH; set PATH to the kvspace prefix bin"
        )
    if r.returncode != 0:
        raise SystemExit(
            f"kvspace clear failed ({r.returncode}): {r.stderr.strip()[:200]}"
        )


def _extract_bench_us(stdout: str) -> tuple[str, float]:
    """从 stdout 提取 __bench_ns: 或 __bench_us: 行，返回 (清理后stdout, us)。"""
    bench_us = 0.0
    lines = stdout.split("\n")
    clean = []
    for line in lines:
        if line.startswith("__bench_ns:"):
            bench_us = float(line.split(":")[1].strip()) / 1000.0
        elif line.startswith("__bench_us:"):
            bench_us = float(line.split(":")[1].strip())
        else:
            clean.append(line)
    return "\n".join(clean), bench_us


def _timed_run(command: list[str], env: dict | None = None) -> tuple[subprocess.CompletedProcess[str], float]:
    result = subprocess.run(command, capture_output=True, text=True,
                            timeout=60, cwd=str(ROOT), env=env)
    _, us = _extract_bench_us(result.stdout)
    return result, us / 1000.0  # 返回 ms，兼容旧格式


def _benchmark_error(results: dict[str, subprocess.CompletedProcess[str]],
                     expects: list[str]) -> str:
    for name, result in results.items():
        if result.returncode != 0:
            return f"{name} exited with status {result.returncode}"
    outputs = {}
    for name, result in results.items():
        clean, _ = _extract_bench_us(result.stdout)
        outputs[name] = clean
    for name, output in outputs.items():
        if any(expected not in output for expected in expects):
            return f"{name} output does not match expected output"
    if len(set(outputs.values())) != 1:
        return "program outputs differ"
    return ""


def _invalid_row(f: Path) -> dict[str, str]:
    return {
        "file": str(f.relative_to(ROOT)),
        "kvlang_ms": "invalid",
        "python_ms": "invalid",
        "c_ms": "invalid",
    }


def _benchmark_file(f: Path, expects: list[str]) -> tuple[dict[str, str], str]:
    rel = str(f.relative_to(ROOT))
    invalid = _invalid_row(f)
    with tempfile.TemporaryDirectory(prefix="kvlang-bench-") as tmp:
        executable = Path(tmp) / "program"
        try:
            compiled = subprocess.run(
                ["gcc", "-O3", str(f.with_suffix(".c")), "-o", str(executable), "-lm"],
                capture_output=True, text=True, timeout=60, cwd=str(ROOT),
            )
        except FileNotFoundError:
            return invalid, "gcc not found"
        except subprocess.TimeoutExpired:
            return invalid, "C compilation timed out"
        if compiled.returncode != 0:
            return invalid, "C compilation failed"

        try:
            _flush_backend()
            kv_result, kv_ms = _timed_run([KV, rel], env=_KV_ENV)
            py_result, py_ms = _timed_run([sys.executable, str(f.with_suffix(".py"))])
            c_result, c_ms = _timed_run([str(executable)])
        except FileNotFoundError as exc:
            return invalid, f"command not found: {exc.filename}"
        except subprocess.TimeoutExpired:
            return invalid, "program timed out"

    error = _benchmark_error(
        {"kvlang": kv_result, "python": py_result, "c": c_result}, expects,
    )
    if error:
        return invalid, error
    return {
        "file": rel,
        "kvlang_ms": f"{kv_ms:.3f}",
        "python_ms": f"{py_ms:.3f}",
        "c_ms": f"{c_ms:.3f}",
    }, ""


def run_benchmarks(files: list[Path], errorexit: bool = False) -> int:
    rows = []
    skipped = invalid = 0
    for f in files:
        if not f.with_suffix(".py").is_file() or not f.with_suffix(".c").is_file():
            skipped += 1
            continue
        expects = parse_expects(f)
        if expects:
            row, error = _benchmark_file(f, expects)
        else:
            row, error = _invalid_row(f), "missing # 期望输出"
        rows.append(row)
        rel = str(f.relative_to(ROOT))
        if error:
            invalid += 1
            print(f"{RED}❌ bench {rel}: invalid — {error}{NC}")
            if errorexit:
                break
        else:
            print(f"{GREEN}✅ bench {rel}{NC}")

    _write_benchmark_csv(rows)
    print(f"{YELLOW}══ VALID:{len(rows) - invalid}  INVALID:{invalid}  SKIP:{skipped} ══{NC}")
    print(f"report: {BENCH_CSV}")
    return invalid


LIBRARIES = {
    "04-ndarray": ("xv",),
    "13-stdlib/duration": ("time/duration",),
    "13-stdlib/math": ("math",),
    "13-stdlib/path": ("string", "path"),
    "13-stdlib/string": ("string",),
    "13-stdlib/time": ("time",),
    "13-stdlib/xv": ("xv",),
    "14-networld": ("networld/python", "networld/shell"),
}


def _run_test_file(f: Path, expects: list[str], env: dict) -> tuple[bool, str]:
    """Rust layout → kvspace(dsn) → runtime（bin/kvlang，链 C ABI），检查输出。"""
    group = f.parent.relative_to(ROOT / "tutorial").as_posix()
    libraries = [ROOT / "stdlib" / (name + ".kv") for name in LIBRARIES.get(group, ())]
    dsn = _case_dsn()
    if dsn == _C_DSN:
        _flush_backend()  # 只有共享后端（redis 等）才需要显式清空
    kernels = sorted((ROOT / "rwkernel").rglob("_*.c"))
    boot = subprocess.run([LAYOUT_BIN, "rwkernel", dsn, "clang", *kernels], capture_output=True,
                          text=True, timeout=60, cwd=str(ROOT),
                          env={**env, "KVSPACE": dsn})
    if boot.returncode != 0:
        return False, f"rwkernel registration failed: {boot.stderr.strip()[:100]}"
    output = []
    for source in [*libraries, f]:
        layout = subprocess.run([LAYOUT_BIN, source, dsn], capture_output=True, text=True,
                                timeout=60, cwd=str(ROOT), env=env)
        if layout.returncode != 0:
            return False, f"{source.name} layout failed: {layout.stderr.strip()[:140]}"
        entries = layout.stdout.removeprefix("ENTRY=").strip().splitlines()
        if source == f and not entries:
            entries = ["test"]
        for name in entries:
            execution = subprocess.run([TERM_BIN, "run", dsn, "/lib/" + name], capture_output=True, text=True,
                                       timeout=CASE_TIMEOUT, cwd=str(ROOT), env={**env, "KVSPACE": dsn})
            if execution.returncode != 0:
                return False, f"{name} exit {execution.returncode}: {execution.stderr.strip()[:140]}"
            output.append(execution.stdout)
    actual = "".join(output)
    ok, detail = _compare_lines(expects, actual)
    return ok, actual[:200] if ok else detail


def _normalize_output_lines(text: str) -> list[str]:
    """按行切分并剥掉行尾空白。

    行尾空白是唯一的归一化：编辑器与不同 printf 实现会在行尾留空格，
    那不是语义差异。除此之外不做任何宽容——不去空行、不排序、不去重、
    不折叠内部空白。
    """
    if not text:
        return []
    return [line.rstrip() for line in text.splitlines()]


def _compare_lines(expects: list[str], actual_stdout: str) -> tuple[bool, str]:
    """逐行完全相同：行数相等且每一行 ==。

    以前这里是 `pat in stdout` 的子串包含，那是个假绿生成器：
    多打印不管、顺序错不管、期望 `1` 还能匹到 `12`。
    """
    expected_lines = [line.rstrip() for line in expects]
    actual_lines = _normalize_output_lines(actual_stdout)
    if len(expected_lines) != len(actual_lines):
        return False, (f"line count {len(actual_lines)} != expected "
                       f"{len(expected_lines)}")
    for ordinal, (want, got) in enumerate(zip(expected_lines, actual_lines), 1):
        if want != got:
            return False, f"line {ordinal}: want {want!r} got {got!r}"
    return True, ""


def main():
    # 三个名字用于 argv 的 default=，所以 global 必须在**任何使用之前**声明。
    global _C_DSN, _BACKEND_TMP, LAYOUT_BIN, TERM_BIN, CASE_TIMEOUT
    ap = argparse.ArgumentParser(description="tutorial test")
    ap.add_argument("--filter", default="", help="按路径子串过滤（如 11-string/01 / 08-leetcode/01）")
    ap.add_argument("--no-build", action="store_true", help="skip make build")
    ap.add_argument("--errorexit", action="store_true", help="exit on first error")
    ap.add_argument("--bench", action="store_true", help="benchmark matching .kv/.py/.c files")
    ap.add_argument("--kvspace", default="",
                    help="DSN，必填且只接受 shm://（如 shm:///tmp/kv.shm）；无默认值")
    ap.add_argument("--layout-bin", default=LAYOUT_BIN, help="kvlanglayout 路径")
    ap.add_argument("--term-bin", default=TERM_BIN, help="kvlang 路径")
    ap.add_argument("--case-timeout", type=int, default=CASE_TIMEOUT,
                    help=f"单用例运行超时（秒），默认 {CASE_TIMEOUT}")
    args = ap.parse_args()
    LAYOUT_BIN, TERM_BIN = args.layout_bin, args.term_bin
    CASE_TIMEOUT = args.case_timeout
    _C_DSN = args.kvspace
    if not _C_DSN:
        ap.error("缺少 --kvspace=：DSN 必填且只接受 shm://，例如 "
                 "--kvspace=shm:///tmp/kv.shm（无默认值）")
    if not _C_DSN.startswith("shm://"):
        ap.error(f"--kvspace 只接受 shm://，收到 {_C_DSN!r}")
    _BACKEND_TMP = tempfile.TemporaryDirectory(prefix="kvlang-tut-")

    files = [f for f in discover(ROOT / "tutorial")
             if args.filter in str(f)]

    print(f"kvlang: {os.path.abspath(KV)}")
    print(f"KVSPACE: {_C_DSN}")
    prefix = "kvlang"

    if args.bench:
        sys.exit(1 if run_benchmarks(files, args.errorexit) else 0)

    if not files:
        print(f"{YELLOW}no .kv files found{NC}")
        sys.exit(0)

    passed = failed = skipped = 0
    failures: list[dict] = []
    for f in files:
        rel = str(f.relative_to(ROOT))
        if _needs_skip(f):
            print(f"{YELLOW}⏭ {prefix} {rel}: extern/wip{NC}")
            skipped += 1
            continue
        expects = parse_expects(f)
        if not expects:
            continue
        try:
            ok, detail = _run_test_file(f, expects, _KV_ENV)
            if ok:
                print(f"{GREEN}✅ {prefix} {rel}{NC}")
                passed += 1
            else:
                print(f"{RED}❌ {prefix} {rel}: {detail}{NC}")
                failures.append({"file": rel, "reason": detail, "expected": "", "stdout": ""})
                failed += 1
            if args.errorexit and failed:
                _write_csv(failures)
                print(f"\n{YELLOW}errorexit: stopping at first failure{NC}")
                sys.exit(1)
        except subprocess.TimeoutExpired:
            print(f"{RED}❌ {prefix} {rel}: timeout{NC}")
            failed += 1
            failures.append({"file": rel, "reason": "timeout", "expected": "", "stdout": ""})
            if args.errorexit:
                _write_csv(failures)
                print(f"\n{YELLOW}errorexit: stopping at first failure{NC}")
                sys.exit(1)

    _write_csv(failures)
    print(f"{YELLOW}══ {GREEN}PASS:{passed}{YELLOW}  {RED}FAIL:{failed}{YELLOW}  SKIP:{skipped} ══{NC}")
    print(f"report: {FAIL_CSV}")
    sys.exit(0 if failed == 0 else 1)


def _write_csv(failures: list[dict]) -> None:
    if not failures:
        FAIL_CSV.write_text("file,reason,expected,stdout\n", encoding="utf-8")
        return
    with open(FAIL_CSV, "w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=["file", "reason", "expected", "stdout"])
        w.writeheader()
        for row in failures:
            w.writerow(row)


def _write_benchmark_csv(rows: list[dict[str, str]]) -> None:
    with open(BENCH_CSV, "w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(
            fh,
            fieldnames=["file", "kvlang_ms", "python_ms", "c_ms"],
            lineterminator="\n",
        )
        w.writeheader()
        w.writerows(rows)


class BenchmarkTest(unittest.TestCase):
    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        self.root = Path(self.tempdir.name)
        self.tutorial = self.root / "tutorial"
        self.tutorial.mkdir()
        self.kvlang = self.root / "kvlang"
        self.kvlang.write_text("#!/bin/sh\nprintf 'answer 42\\n'\n", encoding="utf-8")
        self.kvlang.chmod(0o755)
        self.patchers = [
            mock.patch.object(MODULE, "ROOT", self.root),
            mock.patch.object(MODULE, "KV", str(self.kvlang)),
            mock.patch.object(MODULE, "FAIL_CSV", self.tutorial / "test_failures.csv"),
            mock.patch.object(MODULE, "BENCH_CSV", self.tutorial / "benchmark.csv"),
            mock.patch.object(MODULE, "_flush_backend"),
            mock.patch("builtins.print"),
        ]
        for patcher in self.patchers:
            patcher.start()

    def tearDown(self):
        for patcher in reversed(self.patchers):
            patcher.stop()
        self.tempdir.cleanup()

    def write_fixture(self, python_output="answer 42", include_c=True):
        source = self.tutorial / "case.kv"
        source.write_text("// 期望输出:\n//   answer 42\n", encoding="utf-8")
        source.with_suffix(".py").write_text(
            f"print({python_output!r})\n", encoding="utf-8",
        )
        if include_c:
            source.with_suffix(".c").write_text(
                '#include <stdio.h>\nint main(void) { puts("answer 42"); return 0; }\n',
                encoding="utf-8",
            )
        return source

    def read_rows(self):
        with open(BENCH_CSV, newline="", encoding="utf-8") as fh:
            return list(csv.DictReader(fh))

    @unittest.skipUnless(shutil.which("gcc"), "gcc is required")
    def test_writes_timings_for_matching_outputs(self):
        source = self.write_fixture()

        self.assertEqual(run_benchmarks([source]), 0)

        rows = self.read_rows()
        self.assertEqual(len(rows), 1)
        self.assertEqual(
            list(rows[0]), ["file", "kvlang_ms", "python_ms", "c_ms"],
        )
        self.assertEqual(rows[0]["file"], "tutorial/case.kv")
        self.assertNotIn(b"\r\n", BENCH_CSV.read_bytes())
        for field in ("kvlang_ms", "python_ms", "c_ms"):
            self.assertGreaterEqual(float(rows[0][field]), 0)

    @unittest.skipUnless(shutil.which("gcc"), "gcc is required")
    def test_marks_output_mismatch_invalid(self):
        source = self.write_fixture(python_output="wrong")

        self.assertEqual(run_benchmarks([source]), 1)

        row = self.read_rows()[0]
        self.assertEqual(
            [row["kvlang_ms"], row["python_ms"], row["c_ms"]],
            ["invalid", "invalid", "invalid"],
        )

    @unittest.skipUnless(shutil.which("gcc"), "gcc is required")
    def test_marks_different_outputs_invalid(self):
        source = self.write_fixture(python_output="answer 42 ")

        self.assertEqual(run_benchmarks([source]), 1)

        row = self.read_rows()[0]
        self.assertEqual(row["python_ms"], "invalid")

    def test_skips_missing_counterpart(self):
        source = self.write_fixture(include_c=False)

        self.assertEqual(run_benchmarks([source]), 0)
        self.assertEqual(self.read_rows(), [])

    def test_marks_missing_expected_output_invalid(self):
        source = self.write_fixture()
        source.write_text('println("answer 42")\n', encoding="utf-8")

        self.assertEqual(run_benchmarks([source]), 1)
        self.assertEqual(self.read_rows()[0]["kvlang_ms"], "invalid")

    def test_marks_nonzero_exit_invalid(self):
        failed = subprocess.CompletedProcess(
            [], 1, stdout="answer 42\n", stderr="warning\n",
        )

        self.assertIn(
            "exited with status 1",
            _benchmark_error(
                {"kvlang": failed, "python": failed, "c": failed}, ["answer 42"],
            ),
        )

    def test_stderr_does_not_invalidate_successful_run(self):
        result = subprocess.CompletedProcess(
            [], 0, stdout="answer 42\n", stderr="warning\n",
        )

        self.assertEqual(
            _benchmark_error(
                {"kvlang": result, "python": result, "c": result}, ["answer 42"],
            ),
            "",
        )

    def test_bench_honors_filter_and_no_build(self):
        keep = self.tutorial / "keep.kv"
        drop = self.tutorial / "drop.kv"
        with (
            mock.patch.object(MODULE, "discover", return_value=[drop, keep]),
            mock.patch.object(MODULE, "run_benchmarks", return_value=0) as bench,
            mock.patch.object(subprocess, "run") as run,
            mock.patch.object(
                sys, "argv",
                ["test.py", "--bench", "--no-build", "--filter", "keep", f"--kvspace=shm://{self.root}/store"],
            ),
            self.assertRaises(SystemExit) as exit_context,
        ):
            main()

        self.assertEqual(exit_context.exception.code, 0)
        bench.assert_called_once_with([keep], False)
        run.assert_not_called()

if __name__ == "__main__":
    main()
