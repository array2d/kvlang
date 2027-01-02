// def sqlite/_query(R []char/utf32 #database, R []char/utf32 #statement, R []bit... #parameters) -> (W '[int64]'[]char/utf32 #columns, W '[2]int64'[]char/utf32 #cells, W int64 #rows)
#include "kvlang_runtime.h"
#include "../sql.h"

static int sqlite_query(HostCall *call, sqlite3_stmt *statement) {
    SqlResult result;
    int status = sql_begin(call, &result);
    int count = sqlite3_column_count(statement);
    for (int64_t column = 0; !status && column < count; ++column) {
        const char *name = sqlite3_column_name(statement, column);
        if (!name) return -ENOMEM;
        status = store_text(call->space, integer_member(&result.columns, &column), name, strlen(name));
    }
    int64_t row = 0;
    while (!status) {
        int code = sqlite3_step(statement);
        if (code == SQLITE_DONE) return put_result(call, 2, "int64", &row, sizeof row);
        if (code != SQLITE_ROW) return -EIO;
        for (int column = 0; !status && column < count; ++column) {
            int type = sqlite3_column_type(statement, column);
            if (type == SQLITE_NULL) continue;
            if (type == SQLITE_BLOB) return -ENOTSUP;
            const char *text = (const char *)sqlite3_column_text(statement, column);
            if (!text) return -ENOMEM;
            status = sql_cell(call, &result, row, column, text, sqlite3_column_bytes(statement, column));
        }
        ++row;
    }
    return status;
}

static int rwkernel_sqlite_query(HostCall *call) {
    return sqlite_statement(call, true, sqlite_query);
}
