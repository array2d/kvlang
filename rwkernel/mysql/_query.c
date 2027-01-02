// def mysql/_query(R []char/utf32 #database, R []char/utf32 #statement, R []bit... #parameters) -> (W '[int64]'[]char/utf32 #columns, W '[2]int64'[]char/utf32 #cells, W int64 #rows)
#include "kvlang_runtime.h"
#include "../sql.h"

static int mysql_read_rows(HostCall *call, MYSQL_STMT *statement) {
    MYSQL_RES *metadata = mysql_stmt_result_metadata(statement);
    if (!metadata) return -EIO;
    MYSQL_FIELD *fields = mysql_fetch_fields(metadata);
    unsigned count = mysql_num_fields(metadata);
    MYSQL_BIND *columns = calloc(count, sizeof *columns);
    SqlResult result;
    int status = columns ? sql_begin(call, &result) : -ENOMEM;
    for (int64_t column = 0; !status && column < count; ++column) {
        MYSQL_FIELD field = fields[column];
        if (field.charsetnr == 63 && (field.type == MYSQL_TYPE_BLOB || field.type == MYSQL_TYPE_STRING ||
                                     field.type == MYSQL_TYPE_VAR_STRING || field.type == MYSQL_TYPE_BIT)) {
            status = -ENOTSUP;
            break;
        }
        status = store_text(call->space, integer_member(&result.columns, &column), field.name, field.name_length);
        columns[column].buffer_type = MYSQL_TYPE_STRING;
        columns[column].length = &columns[column].length_value;
        columns[column].is_null = &columns[column].is_null_value;
    }
    mysql_free_result(metadata);
    if (!status && mysql_stmt_bind_result(statement, columns)) status = -EIO;
    int64_t row = 0;
    while (!status) {
        int code = mysql_stmt_fetch(statement);
        if (code == MYSQL_NO_DATA) break;
        if (code && code != MYSQL_DATA_TRUNCATED) {
            status = -EIO;
            break;
        }
        for (unsigned column = 0; !status && column < count; ++column) {
            MYSQL_BIND cell = columns[column];
            if (*cell.is_null) continue;
            cell.buffer_length = *cell.length;
            cell.buffer = malloc(cell.buffer_length + 1);
            if (!cell.buffer) {
                status = -ENOMEM;
                break;
            }
            if (mysql_stmt_fetch_column(statement, &cell, column, 0)) status = -EIO;
            else status = sql_cell(call, &result, row, column, cell.buffer, *cell.length);
            free(cell.buffer);
        }
        ++row;
    }
    free(columns);
    return status ? status : put_result(call, 2, "int64", &row, sizeof row);
}

static int rwkernel_mysql_query(HostCall *call) {
    return mysql_statement(call, true, mysql_read_rows);
}
