import sqlite3
import sys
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


def main():
    with TemporaryDirectory() as directory:
        store = f"shm://{directory}/library"
        register(store, "print", "input", "string", "textindex", "database")
        layout(store, "tutorial/database", "sales", "query")
        native(store)
        compile_functions(store, "sales/_amount", "database/_can_add")
        native(store)
    print("KVSpace tables, indexed joins and grouped sums match SQLite before and after v9")


if __name__ == "__main__":
    main()
