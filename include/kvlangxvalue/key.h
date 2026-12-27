#ifndef KVLANG_XVALUE_KEY_H
#define KVLANG_XVALUE_KEY_H

#include <kvspace/kvspace.h>
#include <stdbool.h>
#include <string.h>

static inline kvspace_segment_t kvlangCoordinate(const int32_t values[2]) {
    kvspace_segment_t segment = {values, 2 * sizeof(int32_t), kvspaceArrayType(KVSPACE_INT32, 2), 0};
    return segment;
}

static inline bool kvlangParameterColumn(kvspace_segment_t segment, int32_t *column) {
    int32_t values[2];
    if (segment.type != kvspaceArrayType(KVSPACE_INT32, 2) || segment.directory || segment.length != sizeof values)
        return false;
    memcpy(values, segment.data, sizeof values);
    if (values[0] || !values[1] || values[1] < -UINT16_MAX || values[1] > UINT16_MAX)
        return false;
    *column = values[1];
    return true;
}

#endif
