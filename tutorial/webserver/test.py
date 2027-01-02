import concurrent.futures
import http.client
import http.server
import os
import re
import select
import socket
import subprocess
import tempfile
import threading
from contextlib import contextmanager
from pathlib import Path

DIRECTORY = Path(__file__).resolve().parent
ROOT = DIRECTORY.parents[1]
PROGRAM = ROOT / "bin/kvlang"
COMPILER = ROOT / "bin/v9"


def command(*arguments, data=b"", success=True):
    result = subprocess.run(arguments, input=data, capture_output=True, timeout=60)
    assert (result.returncode == 0) == success, result
    return result


def prepare(store):
    command(ROOT / "bin/rwkernellayout", store, "clang", *sorted((ROOT / "rwkernel").rglob("_*.c")))
    for name in ("stdio/print", "print", "string/manipulation", "net/endpoint", "net/tcp/stream", "net/http/exchange"):
        command(ROOT / "bin/kvlanglayout", ROOT / "stdlib" / (name + ".kv"), store)
    for source in sorted(DIRECTORY.glob("*.kv")):
        command(ROOT / "bin/kvlanglayout", source, store)


def compile_routes(store):
    result = command(COMPILER, "compile", store, "/lib/", "--rwfunc-only")
    for name in ("webserver/_route", "net/http/_pathmatches", "net/http/_header", "net/http/_success"):
        assert f"/lib/{name}/cpu/".encode() in result.stdout, (name, result)
    assert b"already belongs" not in result.stderr, result
    report = command(COMPILER, "compile", store, "/lib/webserver/route", "--no-publish", "--statistics")
    for name in ("webserver/route", "net/http/pathmatches", "net/http/4", "string/5", "string/eq", "string/1"):
        assert re.search(rb"/lib/" + name.encode() + rb"/[^\n]*fused into webserver/_route", report.stderr), report
    code = command(COMPILER, "emit", store, "/lib/webserver/route", "llvm").stdout
    assert code.count(b"\ndefine ") == 1 and b"@_route(" in code, code
    assert all(name not in code for name in (b"@_pathmatches(", b"@_startswith(", b"@_eq(")), code


@contextmanager
def service(arguments, *, finite=True):
    with subprocess.Popen(arguments, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          env=dict(os.environ, GOMAXPROCS="1")) as process:
        try:
            assert select.select([process.stdout], [], [], 10)[0], arguments
            line = process.stdout.readline()
            assert line, (arguments, process.stderr.read())
            address, port = line.decode().split()
            assert address == "127.0.0.1", line
            yield int(port)
            if finite:
                streams = process.communicate(timeout=10)
                assert process.returncode == 0 and streams == (b"", b""), (arguments, streams)
            else:
                assert process.poll() is None, process.stderr.read()
        finally:
            if process.poll() is None:
                process.terminate()
            process.communicate(timeout=5)


ROUTES = (
    ("GET", "/health", b"", 200, b"ok"),
    ("HEAD", "/health", b"", 200, b""),
    ("GET", "/health?ready=1", b"", 200, b"ok"),
    ("POST", "/echo", b"A\x00B\xff", 200, b"A\x00B\xff"),
    ("POST", "/echo?name=body", b"", 200, b""),
    ("GET", "/echo", b"", 405, b"method not allowed"),
    ("POST", "/health", b"hello", 405, b"method not allowed"),
    ("GET", "/healthcheck", b"", 404, b"not found"),
)


def verify_routes(port):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    connection.connect()
    connected = connection.sock
    try:
        for method, target, body, status, expected in ROUTES:
            assert connection.sock is connected
            connection.request(method, target, body)
            response = connection.getresponse()
            received = response.read()
            assert (response.status, received) == (status, expected), (method, target, response.status, received)
            if method == "HEAD":
                assert response.getheader("Content-Length") == "2"
            if status == 405:
                assert response.getheader("Allow") == ("POST" if target == "/echo" else "GET, HEAD")
    finally:
        connection.close()


def probes(store):
    command(ROOT / "bin/kvlanglayout", "/dev/stdin", store, data=br"""
def transaction(*'[int64]'[]char/utf32 #arguments) -> () {
    net/http/call("POST", "X-Test: local", (*arguments)/0, "A\0B") -> (response/:net/http/Response/)
    (value:[]char/utf32, found:bool) = net/http/header(response/headers, "x-reply")
    println(response/status, response/successful, found, value)
    println(net/http/text(response/body))
    net/http/callbytes("POST", "X-Test: next", (*arguments)/1, response/body, 5000) -> (result/:net/http/Response/)
    println(result/status, result/successful, result/body)
    net/http/head((*arguments)/1) -> (head/:net/http/Response/)
    println(head/status, xvalue/_bodylen(head/body))
    net/http/get((*arguments)/2) -> (redirection/:net/http/Response/)
    println(redirection/status, redirection/successful, xvalue/_bodylen(redirection/body))
    net/http/postjson((*arguments)/1, "{}") -> (last/:net/http/Response/)
    println(last/status, last/body)
}

def localaddresses() -> () {
    addresses/:'[int64]'[]char/utf32 = net/resolve("127.0.0.1")
    println(addresses/0)
}

def endpoint(*'[int64]'[]char/utf32 #arguments) -> () {
    (port:int64, valid:bool) = string/parseint64((*arguments)/0, 10)
    _assert(valid)
    connection:int64 = net/tcp/connect("127.0.0.1", port)
    (address:[]char/utf32, remote:int64) = net/peeraddress(connection)
    println(address, remote)
    net/close(connection)
}

def pause() -> () {
    listener:int64 = net/_listen("127.0.0.1", 0)
    net/_release(listener)
    println("closed")
}

def closed() -> () {
    listener:int64 = net/tcp/listen("127.0.0.1", 0)
    net/close(listener)
    net/close(listener)
}

def missingheader() -> () {
    (value:[]char/utf32, found:bool) = net/http/header("X-Test: one\nX-Extra: two", "test")
    println(found, string/_len(value))
}

def invalidfield() -> () {
    net/http/call("POST", "Content-Length: 1", "http://127.0.0.1:0/", "data") -> (response/:net/http/Response/)
}
""")


def tcp(store):
    run = [PROGRAM, "run", store]
    assert command(*run, "/lib/localaddresses").stdout == b"127.0.0.1\n"
    listener = [*run, "/lib/webserver/echo"]
    with service(listener) as port:
        data = bytes(range(256)) * 330
        with socket.create_connection(("127.0.0.1", port), timeout=5) as connection:
            connection.sendall(data)
            connection.shutdown(socket.SHUT_WR)
            with connection.makefile("rb") as stream:
                assert stream.read() == data
    with service(listener) as port:
        assert command(*run, "/lib/webserver/client", str(port), "你好").stdout == "你好".encode()
    with service(listener) as port:
        assert command(*run, "/lib/endpoint", str(port)).stdout == f"127.0.0.1 {port}\n".encode()
    for entry in ("closed", "invalidfield"):
        failed = command(*run, "/lib/" + entry, success=False)
        assert not failed.stdout and failed.stderr, failed
    active = command(*run, "--pauseafterinstructions=1", "/lib/pause", success=False)
    assert b"[active-network]" in active.stderr, active
    paused = command(*run, "--pauseafterinstructions=2", "/lib/pause")
    identifier = re.search(rb"paused vid=(\d+)", paused.stderr)
    assert identifier, paused
    assert command(PROGRAM, "resume", store, identifier.group(1)).stdout == b"closed\n"


class Receiver(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def respond(self):
        data = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        self.server.requests.append((self.client_address, self.command, self.path, data))
        if self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/unexpected")
            payload = b""
        else:
            self.send_response(400 if self.path == "/error" else 200)
            self.send_header("X-Reply", "hello: there")
            payload = self.headers.get("X-Test", self.headers.get("Content-Type", "")).encode() + data
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(payload)

    do_GET = do_HEAD = do_POST = respond

    def log_message(self, *arguments):
        pass


def client(store):
    assert command(PROGRAM, "run", store, "/lib/missingheader").stdout == b"false 0\n"
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Receiver) as receiver:
        receiver.requests = []
        thread = threading.Thread(target=receiver.serve_forever, args=(0.02,))
        thread.start()
        try:
            base = f"http://127.0.0.1:{receiver.server_port}"
            result = command(PROGRAM, "run", store, "/lib/transaction", base + "/error", base + "/", base + "/redirect")
            assert result.stdout == (b"400 false true hello: there\nlocalA\0B\n200 true nextlocalA\0B\n"
                                     b"200 0\n302 false 0\n200 application/json{}\n"), result
            assert len({item[0] for item in receiver.requests}) == 1, receiver.requests
            assert [item[1:] for item in receiver.requests] == [
                ("POST", "/error", b"A\0B"), ("POST", "/", b"localA\0B"), ("HEAD", "/", b""),
                ("GET", "/redirect", b""), ("POST", "/", b"{}")]
        finally:
            receiver.shutdown()
            thread.join()


def grouped_requests(store):
    for headers, status, body in (({"x-NaMe": "name: value"}, 200, b"name: value"), ({}, 400, b"missing X-Name")):
        with service([PROGRAM, "run", store, "/lib/webserver/headers"]) as port:
            connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            try:
                connection.request("GET", "/", headers=headers)
                response = connection.getresponse()
                assert (response.status, response.read()) == (status, body)
            finally:
                connection.close()


def concurrent_requests(store):
    count = 96
    with service([PROGRAM, "run", store, "/lib/webserver/serve", str(len(ROUTES) + count + 2)]) as port:
        with socket.create_connection(("127.0.0.1", port), timeout=5) as waiting:
            waiting.sendall(b"POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\n\r\nab")
            verify_routes(port)
            result = command(PROGRAM, "run", store, "/lib/webserver/fetch", f"http://127.0.0.1:{port}/health")
            assert result.stdout == b"200 true\nok", result

            def echo(index):
                data = index.to_bytes(4, "little") + bytes(range(256)) * (1 + index % 37)
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("POST", "/echo", data)
                    response = connection.getresponse()
                    assert (response.status, response.read()) == (200, data), index
                finally:
                    connection.close()

            with concurrent.futures.ThreadPoolExecutor(12) as pool:
                list(pool.map(echo, range(count)))
            waiting.sendall(b"cd")
            response = http.client.HTTPResponse(waiting)
            response.begin()
            assert (response.status, response.read()) == (200, b"abcd")


def main():
    os.environ["NO_PROXY"] = os.environ["no_proxy"] = "127.0.0.1,localhost"
    with tempfile.TemporaryDirectory() as directory:
        store = f"shm://{directory}/webserver"
        prepare(store)
        probes(store)
        for mode in ("interpreter", "v9"):
            if mode == "v9":
                compile_routes(store)
            tcp(store)
            client(store)
            grouped_requests(store)
            concurrent_requests(store)
            print(f"TCP and HTTP passed with {mode}")


if __name__ == "__main__":
    main()
