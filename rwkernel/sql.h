#pragma once

#include <ctype.h>
#include <math.h>
#include <sqlite3.h>

typedef struct {
    kvspace_anchor_t columns;
    kvspace_anchor_t cells;
} SqlResult;

static int sql_begin(HostCall *call, SqlResult *result) {
    int status = start_group(call->space, (HostKey){.root = call->outputs[0].binding.path},
                             "'[int64]'[]char/utf32", false, &result->columns);
    if (status) return status;
    return start_group(call->space, (HostKey){.root = call->outputs[1].binding.path},
                       "'[2]int64'[]char/utf32", false, &result->cells);
}

static int sql_cell(HostCall *call, const SqlResult *result, int64_t row, int64_t column,
                    const char *text, size_t length) {
    int64_t position[] = {row, column};
    HostKey cell = {.parent = &result->cells,
                    .member = {position, sizeof position, kvspaceArrayType(KVSPACE_INT64, 2), 0}};
    return store_text(call->space, cell, text, length);
}

static int sql_parameters(HostCall *call) {
    if (!valid_c_strings(call, 2) || !call->inputs[0].length || !call->inputs[1].length) return -EINVAL;
    for (unsigned index = 2; index < call->reads; ++index) {
        KVLangSlot value = call->inputs[index].value;
        if (slot_is(value.type, "int64") || slot_string(value)) continue;
        if (!slot_is(value.type, "float64")) return -EINVAL;
        double number;
        memcpy(&number, value.body.data, sizeof number);
        if (!isfinite(number)) return -EDOM;
    }
    return 0;
}

static int sqlite_statement(HostCall *call, bool query, int (*operation)(HostCall *, sqlite3_stmt *)) {
    int status = sql_parameters(call);
    if (status) return status;
    sqlite3 *database = NULL;
    sqlite3_stmt *statement = NULL;
    const char *tail;
    int flags = query ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    int code = sqlite3_open_v2(call->inputs[0].text, &database, flags, NULL);
    if (code == SQLITE_OK)
        code = sqlite3_prepare_v2(database, call->inputs[1].text, -1, &statement, &tail);
    if (code == SQLITE_OK) {
        while (isspace((unsigned char)*tail)) ++tail;
        if (!statement || *tail || sqlite3_bind_parameter_count(statement) != (int)call->reads - 2 ||
            (sqlite3_column_count(statement) > 0) != query) status = -EINVAL;
    }
    for (int index = 1; !status && code == SQLITE_OK && index <= (int)call->reads - 2; ++index) {
        HostOperand *parameter = &call->inputs[index + 1];
        int64_t integer;
        if (slot_integer(parameter->value, &integer)) {
            code = sqlite3_bind_int64(statement, index, integer);
        } else if (slot_is(parameter->value.type, "float64")) {
            double number;
            memcpy(&number, parameter->value.body.data, sizeof number);
            code = sqlite3_bind_double(statement, index, number);
        } else {
            code = sqlite3_bind_text64(statement, index, parameter->text, parameter->length, SQLITE_STATIC, SQLITE_UTF8);
        }
    }
    if (code != SQLITE_OK) status = -EIO;
    if (!status) status = operation(call, statement);
    if (status == -EIO) fprintf(stderr, "SQLite: %s\n", database ? sqlite3_errmsg(database) : sqlite3_errstr(code));
    sqlite3_finalize(statement);
    sqlite3_close(database);
    return status;
}

#ifdef KVLANG_MYSQL
#include <mysql.h>

static int mysql_statement(HostCall *call, bool query, int (*operation)(HostCall *, MYSQL_STMT *)) {
    int status = sql_parameters(call);
    if (status) return status;
    const char *settings = getenv("KVLANG_MYSQL_DEFAULTS_FILE");
    if (!settings || !*settings) {
        fputs("MySQL requires KVLANG_MYSQL_DEFAULTS_FILE\n", stderr);
        return -EINVAL;
    }
    if (access(settings, R_OK)) return -errno;
    MYSQL *database = mysql_init(NULL);
    if (!database) return -ENOMEM;
    MYSQL_STMT *statement = NULL;
    unsigned count = call->reads - 2;
    MYSQL_BIND *parameters = count ? calloc(count, sizeof *parameters) : NULL;
    if (count && !parameters) status = -ENOMEM;
    if (!status && (mysql_options(database, MYSQL_READ_DEFAULT_FILE, settings) ||
                    mysql_options(database, MYSQL_SET_CHARSET_NAME, "utf8mb4") ||
                    !mysql_real_connect(database, NULL, NULL, NULL, call->inputs[0].text, 0, NULL, 0)))
        status = -EIO;
    if (!status) {
        statement = mysql_stmt_init(database);
        if (!statement || mysql_stmt_prepare(statement, call->inputs[1].text, call->inputs[1].length))
            status = -EIO;
    }
    if (!status && (mysql_stmt_param_count(statement) != count ||
                    (mysql_stmt_field_count(statement) > 0) != query)) status = -EINVAL;
    for (unsigned index = 0; !status && index < count; ++index) {
        HostOperand *parameter = &call->inputs[index + 2];
        MYSQL_BIND *binding = &parameters[index];
        KVLangSlot value = parameter->value;
        if (slot_string(value)) {
            binding->buffer_type = MYSQL_TYPE_STRING;
            binding->buffer = parameter->text;
            binding->buffer_length = parameter->length;
        } else {
            binding->buffer_type = slot_is(value.type, "int64") ? MYSQL_TYPE_LONGLONG : MYSQL_TYPE_DOUBLE;
            binding->buffer = (void *)value.body.data;
            binding->buffer_length = value.body.length;
        }
    }
    if (!status && count && mysql_stmt_bind_param(statement, parameters)) status = -EIO;
    if (!status && mysql_stmt_execute(statement)) status = -EIO;
    if (!status) status = operation(call, statement);
    if (status == -EIO) fprintf(stderr, "MySQL: %s\n", statement ? mysql_stmt_error(statement) : mysql_error(database));
    if (statement) mysql_stmt_close(statement);
    mysql_close(database);
    free(parameters);
    return status;
}
#endif
