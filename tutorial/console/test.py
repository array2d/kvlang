import os
import pty
import select
import subprocess
import tempfile
from contextlib import contextmanager
from pathlib import Path

DIRECTORY = Path(__file__).resolve().parent
ROOT = DIRECTORY.parents[1]
PROGRAM = ROOT / "bin/kvlang"


def check(command, *, data=b"", output=b"", error=b"", status=0):
    result = subprocess.run(command, input=data, capture_output=True, timeout=20)
    assert (result.returncode, result.stdout, result.stderr) == (status, output, error), result


def prepare(store):
    kernels = sorted((ROOT / "rwkernel").rglob("_*.c"))
    subprocess.run([ROOT / "bin/rwkernellayout", store, "clang", *kernels], check=True)

    def layout(source, content=None):
        result = subprocess.run([ROOT / "bin/kvlanglayout", source, store], input=content, capture_output=True, timeout=20)
        assert result.returncode == 0, result

    for source in [ROOT / "stdlib/print.kv", ROOT / "stdlib/string.kv", *sorted(DIRECTORY.glob("*.kv"))]:
        layout(source)
    layout("/dev/stdin", b"""
def terminal_descriptor() -> (*uint8 #descriptor) {
    *descriptor = 3
    if (stdio/_isterminal(0)) { *descriptor = 0 }
    if (stdio/_isterminal(1)) { *descriptor = 1 }
    if (stdio/_isterminal(2)) { *descriptor = 2 }
}
def numbers(*'[int64]'[]char/utf32 #arguments) -> () {
    for (text in *arguments/) {
        (value:int64, valid:bool) = string/parseint64(text, 10)
        println(value, valid)
    }
    (hexadecimal:int64, accepted:bool) = string/parseint64("-Ff", 16)
    println(hexadecimal, accepted)
    (binary:int64, checked:bool) = string/parseint64("102", 2)
    println(binary, checked)
    (last:int64, highest:bool) = string/parseint64("Z", 36)
    println(last, highest)
}
""")


@contextmanager
def start(command, *, stdin, stderr=subprocess.PIPE):
    with subprocess.Popen(command, stdin=stdin, stdout=subprocess.PIPE, stderr=stderr) as process:
        try:
            yield process
        finally:
            if process.poll() is None:
                process.kill()


def pipeline(first, second, data, expected):
    with start(first, stdin=subprocess.PIPE) as producer:
        with start(second, stdin=producer.stdout) as consumer:
            producer.stdout.close()
            producer.stdin.write(data)
            producer.stdin.flush()
            ready, _, _ = select.select([consumer.stdout], [], [], 10)
            producer.stdin.close()
            output, error = consumer.communicate(timeout=20)
            assert ready, "Expected the first line before end of input"
            assert (consumer.returncode, output, error) == (0, expected, b""), (consumer.args, output, error)
        assert (producer.wait(timeout=20), producer.stderr.read()) == (0, b""), producer.args


def terminal(run, command):
    master, keyboard = pty.openpty()
    try:
        for descriptor in range(4):
            streams = [keyboard if index == descriptor else subprocess.DEVNULL for index in range(3)]
            result = subprocess.run([*run, "/lib/terminal_descriptor"], stdin=streams[0],
                                    stdout=streams[1], stderr=streams[2], timeout=10)
            assert result.returncode == descriptor, result
        order = "面包 100\n".encode()
        expected = "面包 100 份\n合计 100 份\n".encode()
        prompt = "餐名 份数（空行查合计）> ".encode()
        os.write(master, order)
        result = subprocess.run(command, stdin=keyboard, capture_output=True, timeout=10)
        assert (result.returncode, result.stdout, result.stderr) == (0, expected, prompt), result
        with start(command, stdin=keyboard, stderr=keyboard) as process:
            transcript = b""
            while prompt not in transcript and select.select([master], [], [], 10)[0]:
                transcript += os.read(master, 4096)
            os.write(master, order)
            while select.select([master, process.stdout], [], [], 10)[0] == [master]:
                transcript += os.read(master, 4096)
            output, _ = process.communicate(timeout=10)
            assert prompt in transcript and process.returncode == 0 and output == expected, (transcript, output)
    finally:
        os.close(master)
        os.close(keyboard)


def exercise(store, directory):
    run = [PROGRAM, "run", store]
    register = [*run, "/lib/console/登记团餐"]
    terminal(run, register)
    check(register, data="牛肉面　2\n\n茶 0\n汤 5".encode(),
          output="牛肉面 2 份\n汤 5 份\n合计 7 份\n".encode(),
          error="已登记 2 份\n份数须为 1 到 98 之间的整数\n".encode())
    check(register, output="合计 0 份\n".encode())
    check([*run, "/lib/numbers", "0", "+17", "-9223372036854775808", "9223372036854775807",
           "-9223372036854775809", "9223372036854775808", "1x", "", "-", " 7"],
          output=b"0 true\n17 true\n-9223372036854775808 true\n9223372036854775807 true\n" +
                 b"0 false\n" * 6 + b"-255 true\n0 false\n35 true\n")

    filter_lines = [*run, "/lib/console/filter"]
    number = [*run, "/lib/console/number_lines"]
    check(filter_lines, status=2, error=b"usage: filter TEXT\n")
    check([*filter_lines, "missing"], data=b"none\n", status=1)
    check([*filter_lines, ""], data=b"\r\nzero\0 \r\nend", output=b"\nzero\0 \nend\n")
    check([*number, "--"], status=2, error=b"usage: number_lines\n")
    pattern = "--中文 "
    data = "skip\n\n--中文 一  \r\nskip\n--中文 二".encode()
    pipeline([*filter_lines, pattern], number, data, "1 --中文 一  \n2 --中文 二\n".encode())
    pipeline(number, [*filter_lines, pattern], data, "3 --中文 一  \n5 --中文 二\n".encode())

    empty = directory / "空 文件"
    binary = directory / "data"
    empty.touch()
    binary.write_bytes(b"\xff\0\n")
    missing = directory / "missing"
    check([*run, "/lib/console/file_report", empty, missing, directory, binary], status=1,
          output=f"0 {empty}\n3 {binary}\n".encode(),
          error="".join(f'file_report: cannot get file size for "{path}"\n' for path in [missing, directory]).encode())
    script = 'printf "%s\\n" "$@"; printf warning >&2; exit 37'
    command = ["/lib/console/run_command", "sh", "-c", script, "sh", "", "--", "a b", "$HOME"]
    expected = b"\n--\na b\n$HOME\n"
    check([*run, command[0], missing], status=127)
    check([*run, *command], output=expected, error=b"warning", status=37)
    with tempfile.TemporaryFile() as report:
        descriptor = report.fileno()
        pause = [*run, "--pauseafterinstructions=1", f"--executionreportdescriptor={descriptor}", *command]
        paused = subprocess.run(pause, pass_fds=[descriptor], capture_output=True, timeout=10)
        assert (paused.returncode, paused.stdout, paused.stderr) == (0, b"", b""), paused
        report.seek(0)
        started, identifier, state, repeated = report.read().split()
        assert started == b"started" and state == b"paused" and identifier == repeated
    check([PROGRAM, "resume", store, identifier], output=expected, error=b"warning", status=37)


def main():
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        store = "shm://" + temporary + "/library"
        for descriptor, redirect in enumerate(["0<&-", "1>&-", "2>&-"]):
            command = ["sh", "-c", 'exec "$@" ' + redirect, "sh", PROGRAM, "run", store, "/lib/console/number_lines"]
            message = f"kvlang: standard descriptor {descriptor} is closed [closed-standard-stream]\n"
            check(command, status=2, error=b"" if descriptor == 2 else message.encode())
        assert not (directory / "library").exists()
        prepare(store)
        exercise(store, directory)
        print("Console programs passed with the interpreter")
        compiler = [ROOT / "bin/v9", "compile", store, "/lib/", "--rwfunc-only"]
        compiled = subprocess.run(compiler, capture_output=True, timeout=60)
        assert compiled.returncode == 0, compiled
        for function in [b"contains", b"parseint64"]:
            assert b"/lib/string/_" + function + b"/cpu/" in compiled.stdout, compiled
        exercise(store, directory)
        print("Console programs passed with v9")


if __name__ == "__main__":
    main()
