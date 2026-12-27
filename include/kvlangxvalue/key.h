#ifndef KVLANG_XVALUE_KEY_H
#define KVLANG_XVALUE_KEY_H

#include <kvspace/kvspace.h>
#include <stdbool.h>
#include <string.h>

enum { KVLANG_PARAMETER_REFERENCE = 8 };

typedef struct KVLangGroupBinding {
    union {
        int (*read)(const struct KVLangGroupBinding *, int64_t, uint64_t *);
        int (*field)(const struct KVLangGroupBinding *, const void *, uint64_t, const char *, void *);
    };
    int (*write)(const struct KVLangGroupBinding *, int64_t, uint64_t);
    void *space;
    kvspace_anchor_t directory;
} KVLangGroupBinding;

static inline bool kvlangValidParameterColumn(int32_t column) {
    return column && column >= -(int32_t)UINT16_MAX && column <= (int32_t)UINT16_MAX;
}

static inline bool kvlangSlotColumn(const uint8_t *body, uint64_t length, int32_t *column) {
    if (length < 5) return false;
    memcpy(column, body, sizeof *column);
    if (!*column) return !body[4] && length > 5;
    if (body[4] != KVLANG_PARAMETER_REFERENCE || !kvlangValidParameterColumn(*column)) return false;
    return length == 5 || (body[5] == '*' && (length == 6 || !body[6] || body[6] == '/'));
}

static inline kvspace_segment_t kvlangCoordinate(const int32_t values[2]) {
    kvspace_segment_t segment = {values, 2 * sizeof(int32_t), kvspaceArrayType(KVSPACE_INT32, 2), 0};
    return segment;
}

static inline bool kvlangParameterColumn(kvspace_segment_t segment, int32_t *column) {
    int32_t values[2];
    if (segment.type != kvspaceArrayType(KVSPACE_INT32, 2) || segment.directory || segment.length != sizeof values)
        return false;
    memcpy(values, segment.data, sizeof values);
    if (values[0] || !kvlangValidParameterColumn(values[1]))
        return false;
    *column = values[1];
    return true;
}

#endif
