#pragma once

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <kvspace/kvspace.h>

enum { RWKERNEL_BINDING_CAPACITY = 4096 };

static inline int rwkernel_implementation(void *space, const kvspace_anchor_t *library, const char *name,
                                         const char *language, const char *architecture, char *path, uint64_t *offset) {
    const char *candidates[] = {language, !strcmp(language, "c") ? "rust" : NULL, NULL};
    int length = (int)strlen(architecture);
    while (length) {
        for (unsigned index = 0; candidates[index]; ++index) {
            int size = snprintf(path, RWKERNEL_BINDING_CAPACITY, "%s/.implementation/%.*s/%s/target",
                                name, length, architecture, candidates[index]);
            if (size < 0 || size >= RWKERNEL_BINDING_CAPACITY) return -ENAMETOOLONG;
            int status = kvspaceResolveOffset(space, path, size, library, KVSPACE_TEXT_STRICT, offset);
            if (status == -ENOENT) continue;
            if (status) return status;
            if (index) return -ENOENT;
            path[size - (sizeof "/target" - 1)] = 0;
            return 0;
        }
        while (length && architecture[--length] != '/') {}
    }
    return -ENOENT;
}
