// def rwkernel _println([]char/utf32|int64|bool|float64... #values) -> ()
#include "kvlang_runtime.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <kvlangxvalue/langtype.h>

static int append_value(KVLangSlot value, char **line, size_t *length) {
    kvlangXvalueStringView type = {(const char *)value.type.data, value.type.length};
    kvlangXvalueLangtype parsed;
    kvlangXvalueLangtypeParse(type, &parsed);
    bool string = parsed.dimension_count == 1 && parsed.base.size == strlen("char/utf32") &&
                  !memcmp(parsed.base.data, "char/utf32", parsed.base.size);
    if (string)
        type = kvlangXvalueStringViewMake("[]char/utf32", strlen("[]char/utf32"));
    bool scalar = parsed.form == KVLANG_XVALUE_FORM_SCALAR &&
        (parsed.scalar == KVLANG_XVALUE_SCALAR_BOOLEAN ||
         (parsed.scalar_width == 8 && (parsed.scalar == KVLANG_XVALUE_SCALAR_SIGNED_INTEGER ||
                                      parsed.scalar == KVLANG_XVALUE_SCALAR_FLOAT)));
    if (!string && !scalar)
        return -EINVAL;
    size_t capacity = value.body.length + 64;
    bool separator = *line != NULL;
    char *grown = realloc(*line, *length + capacity + 1);
    if (!grown)
        return -ENOMEM;
    if (separator)
        grown[(*length)++] = ' ';
    *line = grown;
    size_t written;
    if (!kvlangXvalueTextFromBytes(type.data, type.size, value.body.data, value.body.length,
                                   grown + *length, capacity, &written, NULL))
        return -EINVAL;
    *length += written;
    return 0;
}

int rwkernel_println(KVLangRuntime *runtime, uint64_t identifier, uint16_t reads) {
    char *line = NULL;
    size_t length = 0;
    int status = 0;
    for (int column = 1; !status && column <= reads; ++column) {
        KVLangSlot value;
        status = readhostoperand(runtime, identifier, -column, &value);
        if (!status)
            status = append_value(value, &line, &length);
    }
    if (!status) {
        if (line)
            line[length] = '\n';
        if (fwrite(line ? line : "\n", 1, length + 1, stdout) != length + 1 || fflush(stdout))
            status = -EIO;
    }
    free(line);
    return status;
}
