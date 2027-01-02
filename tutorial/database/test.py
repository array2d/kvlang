import argparse
import os
import sqlite3
import subprocess
import sys
import time
from contextlib import ExitStack, contextmanager
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tutorial.support.commands import PROGRAM, command, compile_functions, layout, register
from tutorial.support.kvspace import read


def reference(records):
    connection = sqlite3.connect(":memory:")
    connection.executescript("""
        CREATE TABLE prices(item TEXT PRIMARY KEY, price INTEGER);
        CREATE TABLE orders(item TEXT, quantity INTEGER);
    """)
    for line in records.splitlines():
        operation, item, number = line.split()
        if operation == "price":
            connection.execute("INSERT INTO prices VALUES (?, ?)", (item, int(number)))
        else:
            quantity = int(number) if operation == "order" else -int(number)
            connection.execute("INSERT INTO orders VALUES (?, ?)", (item, quantity))
    result = connection.execute("""
        SELECT item, SUM(quantity) * price
        FROM orders JOIN prices USING (item)
        GROUP BY item HAVING SUM(quantity) > 0
        ORDER BY MIN(orders.rowid)
    """)
    output = "".join(f"{key} {value}\n" for key, value in result)
    connection.close()
    return output


def native(store):
    def sales(name, records="", output="", error="", database="shop", prices=None):
        paths = [f"/db/{prices or database}/prices/", f"/db/{database}/orders/"]
        binding = "--write=" if name in ("load", "append") else "--read="
        if name == "lookup":
            paths = paths[:1]
        result = command(PROGRAM, "call", store, f"/lib/sales/{name}",
                         *(binding + path for path in paths), source=records, failure=bool(error))
        assert result.stdout == output.encode(), result
        if error:
            assert result.stderr.splitlines()[0] == error.encode(), result
            assert b"[assertion-failed]" in result.stderr, result
        else:
            assert result.stderr == b"", result

    for records in (
        "",
        "price 茶 45\norder 茶 3\ncancel 茶 3\n",
        "price 苹果 7\nprice 苹果汁 0\norder 苹果汁 1\norder 苹果 2\norder 苹果汁 4\n",
        "price 9 3\nprice 09 8\norder 09 2\norder 9 5\ncancel 09 1\n",
        "price a/b 5\nprice a 10\norder a 2\norder a/b 1\ncancel a 2\norder a 1\n",
        "price max 9223372036854775807\norder max 1\n",
    ):
        sales("load", records)
        sales("query", output=reference(records))

    records = "price 茶 125\nprice coffee 0\norder coffee 3\norder 茶 4\n"
    sales("load", records)
    sales("lookup", "tea\n茶\ncoffee\n", "tea 0 false\n茶 125 true\ncoffee 0 true\n")
    sales("load", "price 茶 9\n", database="other")
    sales("query", prices="other", output="茶 36\n")
    sales("load", "price 茶 9223372036854775807\n", database="other")
    sales("query", prices="other", error="amount overflow")
    extra = "order 茶 1\ncancel coffee 2\n"
    sales("append", extra)
    sales("query", output=reference(records + extra))
    assert int.from_bytes(read(store, "/db/shop/prices/values/@int64:0")[0], "little") == 125
    for record, error in (
        ("price 茶 5", "duplicate price"),
        ("order tea 5", "missing price"),
        ("order 茶 nan", "expected a nonnegative integer"),
        ("order 茶 0", "expected a positive quantity"),
        ("order 茶 9223372036854775807", "amount overflow"),
        ("order coffee 9223372036854775807", "quantity overflow"),
        ("cancel 茶 6", "cancellation exceeds orders"),
        ("price bad -1", "expected a nonnegative integer"),
        ("price bad 9223372036854775808", "expected a nonnegative integer"),
        ("move 茶 1", "unknown operation"),
        ("order 茶", "expected operation, item and number"),
    ):
        sales("append", record + "\n", error=error)
    sales("query", output=reference(records + extra))


@contextmanager
def mysql_server(executable):
    with TemporaryDirectory(prefix="kvlang-mysql-", dir="/tmp") as directory:
        root = Path(directory)
        socket = root / "mysql.sock"
        settings = root / "client.cnf"
        information = root / "mysql.log"
        settings.write_text(f"[client]\nuser=root\nprotocol=socket\nsocket={socket}\n")
        settings.chmod(0o600)
        server = [executable, "--no-defaults", f"--datadir={root / 'store'}",
                  f"--socket={socket}", f"--pid-file={root / 'server.pid'}", f"--log-error={information}",
                  "--skip-networking", "--mysqlx=OFF", "--skip-log-bin", "--secure-file-priv=NULL"]
        subprocess.run([*server, "--initialize-insecure"], check=True, timeout=60)
        process = subprocess.Popen(server)
        try:
            sibling = Path(executable).with_name("mysql")
            client = [sibling if sibling.exists() else "mysql", "--no-defaults", "--no-login-paths",
                      "--user=root", "--protocol=SOCKET", f"--socket={socket}", "--batch", "--skip-column-names"]
            start = time.monotonic()
            while True:
                if process.poll() is not None or time.monotonic() - start > 40:
                    raise RuntimeError(information.read_text()[-1400:])
                if socket.exists():
                    ready = subprocess.run([*client, "-e", "CREATE DATABASE kvlang_test CHARACTER SET utf8mb4"],
                                           capture_output=True, timeout=5)
                    if not ready.returncode:
                        break
                time.sleep(0.1)
            yield dict(os.environ, KVLANG_MYSQL_DEFAULTS_FILE=str(settings)), client
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=30)


def connector(store, engine, database, environment):
    def run(name, *arguments, failure=False):
        return command(PROGRAM, "run", store, f"/lib/{engine}tests/{name}", database,
                       *arguments, failure=failure, environment=environment)

    item = "O'Brien/茶"
    note = "𠀋" * 1025
    result = run("insert", item, note)
    assert result.stdout == b"0\n1\n1\n1\n", result
    result = run("select", item, note)
    assert result.stdout == b"2 4\n0 true false\n19 true true\nfalse true\n", result
    for name in ("missing", "surplus", "unsupported", "multiple", "wrong", "constraint", "bounds",
                 "invalid_integer", "binary", "write_as_query"):
        rejected = run(name, failure=True)
        assert not rejected.stdout, rejected
    assert run("select", item, note).stdout == result.stdout


def prepare_connector(store, engine):
    layout(store, "stdlib", f"database/sql/{engine}/driver")
    layout(store, "tutorial/database", engine)
    program = """
lib ENGINEtests/ {
    def insert(*'[int64]'[]char/utf32 #arguments) -> () {
        name:[]char/utf32 = (*arguments)/0
        println(database/sql/ENGINE/execute(name, "CREATE TABLE prices(item VARCHAR(255) PRIMARY KEY, price BIGINT, note TEXT, weight DOUBLE)"))
        println(database/sql/ENGINE/execute(name, "INSERT INTO prices VALUES (?, ?, NULL, ?)", (*arguments)/1, 0, 1.25))
        println(database/sql/ENGINE/execute(name, "INSERT INTO prices VALUES (?, ?, ?, ?)", "free", 22, "", 2.5))
        println(database/sql/ENGINE/execute(name, "UPDATE prices SET price = ? WHERE item = ?", 19, "free"))
    }
    def select(*'[int64]'[]char/utf32 #arguments) -> () {
        name:[]char/utf32 = (*arguments)/0
        result/:database/sql/Result/ = database/sql/ENGINE/query(name, "SELECT item, price, note, weight FROM prices WHERE weight >= ? ORDER BY price", 1.25)
        println(result/rows, kvspace/_listlen(result/columns/))
        _assert(database/sql/column(result/, "missing") == -1)
        column:int64 = database/sql/column(result/, "price")
        row:int64 = 0
        while (row < result/rows) {
            (item:[]char/utf32, named:bool) = database/sql/text(result/, row, 0)
            (price:int64, priced:bool) = database/sql/integer(result/, row, column)
            (note:[]char/utf32, present:bool) = database/sql/text(result/, row, 2)
            _assert(named && string/empty(note))
            if (row == 0) { _assert(string/eq(item, (*arguments)/1)) }
            println(price, priced, present)
            row = row + 1
        }
        result/ = database/sql/ENGINE/query(name, "SELECT NULL, ?, 9223372036854775807", (*arguments)/2)
        (missing:int64, found:bool) = database/sql/integer(result/, 0, 0)
        (long:[]char/utf32, complete:bool) = database/sql/text(result/, 0, 1)
        (number:int64, exact:bool) = database/sql/integer(result/, 0, 2)
        _assert(exact && number == 9223372036854775807 && missing == 0)
        println(found, complete && string/eq(long, (*arguments)/2))
        result/ = database/sql/ENGINE/query(name, "SELECT item FROM prices WHERE price < ?", 0)
        _assert(result/rows == 0 && database/sql/column(result/, "item") == 0)
    }
    def bounds(*'[int64]'[]char/utf32 #arguments) -> () {
        result/:database/sql/Result/ = database/sql/ENGINE/query((*arguments)/0, "SELECT NULL")
        (text:[]char/utf32, found:bool) = database/sql/text(result/, 1, 0)
    }
    def invalid_integer(*'[int64]'[]char/utf32 #arguments) -> () {
        result/:database/sql/Result/ = database/sql/ENGINE/query((*arguments)/0, "SELECT '12x'")
        (value:int64, present:bool) = database/sql/integer(result/, 0, 0)
    }
    def binary(*'[int64]'[]char/utf32 #arguments) -> () {
        result/:database/sql/Result/ = database/sql/ENGINE/query((*arguments)/0, "SELECT X'410042'")
    }
    def write_as_query(*'[int64]'[]char/utf32 #arguments) -> () {
        result/:database/sql/Result/ = database/sql/ENGINE/query((*arguments)/0, "DELETE FROM prices")
    }
"""
    invalid = {
        "missing": '"UPDATE prices SET price = ?"',
        "surplus": '"DELETE FROM prices", 1',
        "unsupported": '"DELETE FROM prices WHERE price = ?", true',
        "multiple": '"DELETE FROM prices; DELETE FROM prices"',
        "wrong": '"SELECT price FROM prices"',
        "constraint": '"INSERT INTO prices(item, price) VALUES (?, ?)", "free", 2',
    }
    for name, arguments in invalid.items():
        program += (f"    def {name}(*'[int64]'[]char/utf32 #arguments) -> () {{\n"
                    f"        println(database/sql/ENGINE/execute((*arguments)/0, {arguments}))\n    }}\n")
    command("bin/kvlanglayout", "/dev/stdin", store, source=(program + "}\n").replace("ENGINE", engine))


def export_sqlite(store, prices, path, expected):
    output = command(PROGRAM, "call", store, "/lib/sales/export_sqlite",
                     f"--read={prices}", source=f"{path}\n")
    assert output.stdout == f"{len(expected)}\n".encode(), output
    connection = sqlite3.connect(path)
    assert connection.execute("SELECT * FROM prices ORDER BY price").fetchall() == expected
    connection.close()


def mysql(store, environment, client, directory):
    connector(store, "mysql", "kvlang_test", environment)
    result = subprocess.run([*client, "kvlang_test", "-e", "SELECT COUNT(*), SUM(price) FROM prices"],
                            capture_output=True, check=True, timeout=10)
    assert result.stdout == b"2\t19\n", result
    prices = "/db/mysql/prices/"
    command(PROGRAM, "call", store, "/lib/sales/import_mysql", f"--write={prices}",
            source="kvlang_test\n", environment=environment)
    subprocess.run([*client, "kvlang_test", "-e", "DROP TABLE prices"], check=True, timeout=10)
    result = command(PROGRAM, "call", store, "/lib/sales/lookup", f"--read={prices}",
                     source="O'Brien/茶\nfree\n")
    assert result.stdout == "O'Brien/茶 0 true\nfree 19 true\n".encode(), result
    command(PROGRAM, "call", store, "/lib/sales/load", "--write=/db/local/prices/", "--write=/db/local/orders/",
            source="price free 12\nprice O'Brien/茶 9\norder free 4\norder O'Brien/茶 2\ncancel free 1\n")
    result = command(PROGRAM, "call", store, "/lib/sales/query", f"--read={prices}", "--read=/db/local/orders/")
    assert result.stdout == "free 57\nO'Brien/茶 0\n".encode(), result
    export_sqlite(store, prices, directory / "imported.db", [("O'Brien/茶", 0), ("free", 19)])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mysqlserver", type=Path, help="Path to mysqld for a private test instance")
    options = parser.parse_args()
    with TemporaryDirectory() as directory, ExitStack() as resources:
        store = f"shm://{directory}/library"
        register(store, "stdio/stream/input", "string/manipulation", "string/index/trie", "database/table", "database/sql/result")
        layout(store, "tutorial/database", "sales", "query")
        prepare_connector(store, "sqlite")
        if options.mysqlserver:
            prepare_connector(store, "mysql")
            environment, client = resources.enter_context(mysql_server(options.mysqlserver))
        for execution in ("interpreter", "v9"):
            if execution == "v9":
                compile_functions(store, "sales/_amount", "database/_can_add")
            folder = Path(directory) / execution
            folder.mkdir()
            native(store)
            connector(store, "sqlite", str(folder / "example.db"), os.environ)
            export_sqlite(store, "/db/shop/prices/", folder / "export.db", [("coffee", 0), ("茶", 125)])
            if options.mysqlserver:
                mysql(store, environment, client, folder)
            print(execution, "KVSpace and SQLite passed", "with MySQL" if options.mysqlserver else "")


if __name__ == "__main__":
    main()
