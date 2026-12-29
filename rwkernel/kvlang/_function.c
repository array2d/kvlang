// def kvlang/_function([]char/utf32 #name) -> (map #function)
#include "kvlang_runtime.h"
#include <kvlang/layout.h>

typedef struct {
    void *space;
    kvspace_anchor_t names, types, flags, literals, values, integers, lines, columns, reads, writes;
    kvspace_anchor_t source;
    int64_t row, read_count, write_count;
    int status;
} FunctionTable;

static HostKey function_coordinate(const kvspace_anchor_t *parent, const int64_t position[2]) {
    return (HostKey){.parent = parent, .member = {position, 2 * sizeof *position, kvspaceArrayType(KVSPACE_INT64, 2), 0}};
}

static void function_integer(FunctionTable *table, HostKey key, int64_t value) {
    if (!table->status)
        table->status = store_member(table->space, key, &value, sizeof value, "int64");
}

static void function_counts(FunctionTable *table) {
    function_integer(table, integer_member(&table->reads, &table->row), table->read_count);
    function_integer(table, integer_member(&table->writes, &table->row), table->write_count);
    table->read_count = table->write_count = 0;
}

static int function_literal(FunctionTable *table, const int64_t position[2]) {
    int32_t coordinate[2] = {(int32_t)position[0], (int32_t)position[1]};
    HostKey original = {.parent = &table->source, .member = {coordinate, sizeof coordinate, kvspaceArrayType(KVSPACE_INT32, 2), 0}};
    KVLangSlot value;
    int status = read_group_member(table->space, original, &value);
    if (status) return status;
    char type[KVLANG_PATH_CAPACITY];
    if (value.type.length >= sizeof type) return -EOVERFLOW;
    memcpy(type, value.type.data, value.type.length);
    type[value.type.length] = 0;
    status = store_member(table->space, function_coordinate(&table->values, position), value.body.data, value.body.length, type);
    if (status || type[0] == '[' || type[0] == '*' || !value.body.length) return status;
    if (!strcmp(type, "int64"))
        return store_member(table->space, function_coordinate(&table->integers, position), value.body.data, value.body.length, type);
    char literal[128];
    size_t length;
    if (!kvlangXvalueTextFromBytes(type, value.type.length, value.body.data, value.body.length,
                                  literal, sizeof literal, &length, NULL)) return -EINVAL;
    return store_text(table->space, function_coordinate(&table->literals, position), literal, length);
}

static void function_cell(void *context, uint32_t row, int32_t column, const char *name, size_t name_length,
                          const char *kind, size_t kind_length, uint64_t bits, int32_t line, int32_t offset,
                          const char *characters, size_t character_bytes) {
    (void)characters;
    (void)character_bytes;
    FunctionTable *table = context;
    if (table->status) return;
    int64_t position[2] = {row, column};
    if (!column) {
        function_counts(table);
        table->row = row;
        function_integer(table, integer_member(&table->lines, &table->row), line);
        function_integer(table, integer_member(&table->columns, &table->row), offset);
        kind = bits & 1 ? "rwfunc" : "rwkernel";
        kind_length = strlen(kind);
        bits &= ~UINT64_C(1);
    } else if (column < 0) {
        ++table->read_count;
    } else {
        ++table->write_count;
    }
    if (!row || !column)
        function_integer(table, function_coordinate(&table->flags, position), (int64_t)bits);
    if (!table->status)
        table->status = store_text(table->space, function_coordinate(&table->names, position), name, name_length);
    if (!table->status)
        table->status = store_text(table->space, function_coordinate(&table->types, position), kind, kind_length);
    if (!table->status && row && column < 0 && !name_length)
        table->status = function_literal(table, position);
}

static int rwkernel_kvlang_function(HostCall *call) {
    if (!valid_c_strings(call, 1) || !call->inputs[0].length) return -EINVAL;
    const char *name = call->inputs[0].text;
    char path[KVLANG_PATH_CAPACITY];
    if (snprintf(path, sizeof path, "/lib/%s/.text/", name) >= (int)sizeof path) return -ENAMETOOLONG;
    FunctionTable table = {.space = call->space};
    kvspace_anchor_t root;
    int status = start_group(call->space, (HostKey){.root = call->outputs->binding.path}, "map", false, &root);
    if (status) return status;
    const char *text = "'[2]int64'[]char/utf32";
    const char *integer = "'int64'int64";
    struct {
        const char *name, *type;
        kvspace_anchor_t *anchor;
    } fields[] = {
        {"names", text, &table.names}, {"types", text, &table.types}, {"flags", "'[2]int64'int64", &table.flags},
        {"integers", "'[2]int64'int64", &table.integers},
        {"literals", text, &table.literals}, {"values", "map", &table.values}, {"lines", integer, &table.lines},
        {"columns", integer, &table.columns}, {"reads", integer, &table.reads}, {"writes", integer, &table.writes},
    };
    char error[4096] = {0};
    status = kvspaceAnchorOf(call->space, path, strlen(path), NULL, KVSPACE_TEXT_LITERAL, &table.source);
    if (status == -ENOENT) {
        snprintf(error, sizeof error, "expected rwfunc %s", name);
        return store_text(call->space, string_member(&root, "error"), error, strlen(error));
    }
    if (status) return status;
    for (size_t index = 0; index < sizeof fields / sizeof fields[0]; ++index) {
        status = start_group(call->space, string_member(&root, fields[index].name), fields[index].type, false, fields[index].anchor);
        if (status) return status;
    }
    void *source;
    LayoutLibrary *library = kvlangLayoutOpenLibrary(call->connection, &source);
    if (!library) return -EIO;
    int result = kvlangLayoutVisitFunction(library, name, &table, function_cell, error, sizeof error);
    kvlangLayoutCloseLibrary(library);
    if (result >= 0) {
        function_counts(&table);
        function_integer(&table, string_member(&root, "rows"), table.row);
    }
    if (table.status) return table.status;
    return store_text(call->space, string_member(&root, "error"), error, strlen(error));
}
