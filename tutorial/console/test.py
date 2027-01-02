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

    for name in ("stdio/print", "print", "stdio/stream/input", "string/manipulation", "flag/parse", "string/index/trie"):
        layout(ROOT / "stdlib" / (name + ".kv"))
    for source in sorted(DIRECTORY.glob("*.kv")):
        layout(source)
    layout("/dev/stdin", b"""
def parse_arguments(*'[int64]'[]char/utf32 #arguments) -> (*uint8 #exitcode) {
    definitions/:'[int64]'[]char/utf32 = {"--label=", "--quiet"}
    flag/parse(*arguments/, definitions/) -> (options/:'[int64]'[]char/utf32, positional/:'[int64]'[]char/utf32,
        diagnostic:[]char/utf32)
    if (!string/empty(diagnostic)) {
        stdio/printerrorln(diagnostic)
        *exitcode = 2
        return
    }
    if (options/0 != None) { println("label", options/0) }
    if (options/1 != None) { println("quiet") }
    index:int64 = 0
    while (index < kvspace/_listlen(positional/)) {
        println("positional", positional/{index})
        index = index + 1
    }
    *exitcode = 0
}
def text_positions() -> () {
    index/:string/index/Index/ = {}
    while (true) {
        (text:[]char/utf32, hasline:bool) = stdio/stream/readline()
        if (!hasline) { break }
        previous:int64 = string/index/find(index/, text)
        string/index/insert(text) -> (index/, position:int64, inserted:bool)
        println(previous, position, inserted, string/index/find(index/, text), index/count, index/texts/{position})
    }
}
def terminal_descriptor() -> (*uint8 #descriptor) {
    *descriptor = 3
    if (stdio/stream/isterminal(0)) { *descriptor = 0 }
    if (stdio/stream/isterminal(1)) { *descriptor = 1 }
    if (stdio/stream/isterminal(2)) { *descriptor = 2 }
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
def mixed_input() -> () {
    (first:[]char/utf32, present:bool) = stdio/stream/readline()
    data:[]uint8 = stdio/stream/readbytes(3)
    _assert(ndarray/_numel(data) == 3)
    (last:[]char/utf32, more:bool) = stdio/stream/readline()
    println(present, first)
    print(data)
    println(more, last)
}
def count_bytes() -> () {
    println(ndarray/_numel(stdio/stream/readbytes(8)))
}
def read_then_run() -> (*uint8 #exitcode) {
    (first:[]char/utf32, present:bool) = stdio/stream/readline()
    println(present, first)
    arguments/:'[int64]'[]char/utf32 = {"cat"}
    environment/:'[int64]'[]char/utf32 = {}
    *exitcode, _, _ = networld/proc/_exec(arguments/, environment/)
}
def invalid_limit(*'[int64]'[]char/utf32 #arguments) -> () {
    (limit:int64, valid:bool) = string/parseint64((*arguments)/0, 10)
    print(stdio/stream/readbytes(limit))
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
            assert ready, "Expected output before end of input"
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


def pause_input(command, count, data, expected):
    program, action, store, *arguments = command
    reader, writer = os.pipe()
    with os.fdopen(reader, "rb") as stream:
        with os.fdopen(writer, "wb") as source:
            source.write(data)
        pause = [program, action, store, f"--pauseafterinstructions={count}", *arguments]
        paused = subprocess.run(pause, stdin=stream, capture_output=True, timeout=10)
        assert paused.returncode == 0 and paused.stderr.startswith(b"paused vid="), paused
        identifier = paused.stderr.split(b"=")[1].strip()
        result = subprocess.run([program, "resume", store, identifier], stdin=stream, capture_output=True, timeout=10)
        assert (result.returncode, paused.stdout + result.stdout, result.stderr) == (0, expected, b""), result


def byte_streams(run, directory):
    copy = [*run, "/lib/console/copy_bytes"]
    check(copy)
    block = bytes(range(256)) * 513
    check(copy, data=block, output=block)
    pipeline(copy, copy, b"\0\xffA", b"\0\xffA")
    file = directory / "块 文件"
    file.write_bytes(block)
    missing = directory / "missing"
    check([*copy, file, "-", missing, directory, "-", file], data=b"\0\xff", status=1,
          output=block + b"\0\xff" + block,
          error="".join(f'copy_bytes: cannot read "{path}"\n' for path in [missing, directory]).encode())
    data = b"first\r\n\xff\0A" + "尾\n".encode()
    expected = b"true first\n\xff\0A" + "true 尾\n".encode()
    check([*run, "/lib/mixed_input"], data=data, output=expected)
    check([*run, "/lib/count_bytes"], data=b"abc", output=b"3\n")
    check([*run, "/lib/count_bytes"], output=b"0\n")
    check([*run, "/lib/read_then_run"], data=data, output=b"true first\n" + data.split(b"\n", 1)[1])
    for count in [1, 2, 5, 8]:
        pause_input([*run, "/lib/mixed_input"], count, data, expected)
    for limit in ["0", "-1"]:
        invalid = subprocess.run([*run, "/lib/invalid_limit", limit], input=b"data", capture_output=True, timeout=10)
        assert invalid.returncode == 1 and not invalid.stdout and b"/lib/stdio/stream/readbytes/.text/" in invalid.stderr, invalid
    with open(os.devnull, "wb") as write_only:
        failed = subprocess.run(copy, stdin=write_only, capture_output=True, timeout=10)
        assert failed.returncode == 1 and not failed.stdout and b"/lib/stdio/stream/readbytes/.text/" in failed.stderr, failed


def arguments(run):
    parse = [*run, "/lib/parse_arguments"]
    check([*parse, "--quiet", "--label=two=words", "empty", "", "--", "--quiet"],
          output=b"label two=words\nquiet\npositional empty\npositional \npositional --quiet\n")
    check([*parse, "--label", "--quiet"], output=b"label --quiet\n")
    check([*parse, "--label="], output=b"label \n")
    check([*parse, "--label", "-1", "-", "--", ""], output=b"label -1\npositional -\npositional \n")
    for original, reason in [
        (["--bad/option"], "unknown option --bad/option"),
        (["--quiet", "--quiet"], "duplicate option --quiet"),
        (["--quiet=yes"], "unexpected value for --quiet"),
        (["--label"], "missing value for --label"),
    ]:
        check([*parse, *original], status=2, error=(reason + "\n").encode())


def text_streams(run):
    positions = [*run, "/lib/text_positions"]
    check(positions, data=b"\na/b\na\n\na/b\n",
          output=b"-1 0 true 0 1 \n-1 1 true 1 2 a/b\n-1 2 true 2 3 a\n0 0 false 0 3 \n1 1 false 1 3 a/b\n")
    shared = "🍐".encode() * 4096
    check(positions, data=shared + b"\n" + shared + b"\0\n" + shared + b"\n",
          output=b"-1 0 true 0 1 " + shared + b"\n-1 1 true 1 2 " + shared + b"\0\n0 0 false 0 2 " + shared + b"\n")
    tail = [*run, "/lib/console/tail"]
    usage = b"usage: tail [--lines=N | --lines N | --help]\n"
    check(tail)
    check(tail, data=b"discard\n" + b"line\n" * 10, output=b"line\n" * 10)
    pause_input(tail, 25, b"drop\n" + b"last\n" * 10, b"last\n" * 10)
    check([*tail, "--lines", "2"], data="0\n1\n2\n\r\n末行".encode(), output="\n末行\n".encode())
    check([*tail, "--lines=0"], data=b"unused")
    check([*tail, "--lines=9223372036854775807"], data=b"one\n\ntwo", output=b"one\n\ntwo\n")
    check([*tail, "--help"], output=usage)
    for extra in [["--lines=2", "--help"], ["--"], ["--help", "--"], ["--lines=2", "--lines=3"]]:
        check([*tail, *extra], status=2, error=usage)
    for option in ["--lines", "--lines=", "--lines=-1", "--lines=+1", "--lines=9223372036854775808"]:
        check([*tail, option], status=2, error=usage)

    frequency = [*run, "/lib/console/word_frequency"]
    check(frequency, data="\t\n　".encode())
    pause_input(frequency, 27, b"a ab\nab a", b"2 a\n2 ab\n")
    check([*frequency, "extra"], status=2, error=b"usage: word_frequency\n")
    check(frequency, data="a/b / a a/b\t@int64:1 1\n🦉　a\0b 🦉 / A a".encode(),
          output="2 a/b\n2 /\n2 a\n1 @int64:1\n1 1\n2 🦉\n1 a\0b\n1 A\n".encode())


def exercise(store, directory):
    run = [PROGRAM, "run", store]
    arguments(run)
    byte_streams(run, directory)
    text_streams(run)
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
