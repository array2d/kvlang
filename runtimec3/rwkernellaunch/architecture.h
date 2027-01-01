#pragma once

#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <kvspace/kvspace.h>

enum { RWKERNEL_BINDING_CAPACITY = 4096 };

static inline bool rwkernel_matches_architecture(const char *architecture, const void *scope, size_t length) {
    return length && length <= strlen(architecture) && !memcmp(scope, architecture, length) &&
           (!architecture[length] || architecture[length] == '/');
}

static inline int rwkernel_scope(void *space, const kvspace_anchor_t *root, const char *language,
                                 const char **selected, uint64_t *offset) {
    const char *suffix = *selected;
    if (*suffix) {
        const char *segment = suffix + 1;
        size_t length = strcspn(segment, "/");
        kvspace_segment_t child = {segment, length, KVSPACE_STRING, 1};
        kvspace_anchor_t directory;
        int status = kvspaceAnchorOf(space, &child, 1, root, KVSPACE_KEY_SEGMENTS, &directory);
        if (!status) {
            *selected = segment + length;
            status = rwkernel_scope(space, &directory, language, selected, offset);
        }
        if (status != -ENOENT) return status;
        *selected = suffix;
    }
    kvspace_segment_t target[] = {{language, strlen(language), KVSPACE_STRING, 1}, {"target", 6, KVSPACE_STRING, 0}};
    int status = kvspaceResolveOffset(space, target, 2, root, KVSPACE_KEY_SEGMENTS, offset);
    if (status != -ENOENT || strcmp(language, "c")) return status;
    status = kvspaceResolveOffset(space, "rust/target", 11, root, KVSPACE_TEXT_LITERAL, offset);
    return status ? status : -ENOEXEC;
}

static inline int rwkernel_implementation(void *space, const kvspace_anchor_t *library, const char *name,
                                         const char *language, const char *architecture, char *path, uint64_t *offset) {
    static const char prefix[] = "/.implementation/";
    size_t length = strlen(name), base = length + sizeof prefix - 1;
    size_t family = strcspn(architecture, "/");
    if (base + strlen(architecture) + strlen(language) + 2 > RWKERNEL_BINDING_CAPACITY) return -ENAMETOOLONG;
    memcpy(path, name, length);
    memcpy(path + length, prefix, sizeof prefix - 1);
    memcpy(path + base, architecture, family);
    path[base + family] = '/';
    kvspace_anchor_t root;
    int status = kvspaceAnchorOf(space, path, base + family + 1, library, KVSPACE_TEXT_STRICT, &root);
    if (status) return status;
    const char *selected = architecture + family;
    status = rwkernel_scope(space, &root, language, &selected, offset);
    if (status) return status == -ENOEXEC ? -ENOENT : status;
    size_t scope = selected - architecture;
    memcpy(path + base, architecture, scope);
    path[base + scope] = '/';
    strcpy(path + base + scope + 1, language);
    return 0;
}
