#define BLOCKMALLOC_IMPLEMENTATION
#define NESTEDSLOTBOXMALLOC_IMPLEMENTATION
#include "kvspace_key.h"
#include "kvspace_recovery.h"
#include "vthread.h"

static kvspace_t store;
_Alignas(128) static uint8_t keys[2 * 1024 * 1024];
_Alignas(128) static uint8_t metadata[256 * 1024];
_Alignas(128) static uint8_t values[2 * 1024 * 1024];

void *kvspaceConnect(const char *address) {
    if (store.header || strcmp(address, "browser")) return NULL;
    store.header = (kvspace_header_t *)keys;
    store.keys = keys + KEY_REGION_OFFSET;
    store.header->key_region_size = sizeof keys - KEY_REGION_OFFSET;
    store.header->allocator_head_size = sizeof metadata;
    store.header->value_region_size = sizeof values;
    store.region_keys.file_descriptor = -1;
    store.region_keys.base = keys;
    store.region_keys.mapped = sizeof keys;
    store.region_header.base = metadata;
    store.region_data.base = values;
    if (nestedslotboxmalloc_initialize(metadata, sizeof metadata, sizeof values,
        NESTEDSLOTBOXMALLOC_SEPARATE, NESTEDSLOTBOXMALLOC_BIN_PACKING)) return NULL;
    return initialize_index(&store) == KVSPACE_OK ? &store : NULL;
}

uint8_t *kvspaceXvalueInProcessAddress(void *handle) {
    return ((kvspace_t *)handle)->region_data.base;
}

void kvspaceClose(void *handle) {}
int index_enter(kvspace_t *instance, bool writing) { return KVSPACE_OK; }
void index_leave(kvspace_t *instance, bool writing) {}
int region_map(shared_memory_region_t *region, size_t size) { return -1; }

uint64_t binding_offset(kvspace_t *instance, uint64_t binding) {
    if (managed_binding(binding)) __builtin_trap();
    return binding;
}

int commit_resource_binding(kvspace_t *instance, key_node_t *node, unsigned directory, uint64_t value,
                            uint32_t length, uint16_t attributes) {
    __builtin_trap();
}

uint8_t *browser_value(const uint8_t *path, uint32_t length) {
    uint64_t offset;
    int status = kvspaceResolveOffset(&store, path, length, NULL, KVSPACE_TEXT_STRICT, &offset);
    if (status != KVSPACE_OK) __builtin_trap();
    return values + offset + KVSPACE_XVALUE_HEAD_LEN;
}


int kvspaceReadResource(void *handle, const void *key, uint64_t length, const kvspace_anchor_t *anchor,
                        kvspace_key_format_t format, kvspace_resource_t *resource,
                        void *buffer, uint64_t capacity, uint64_t *out_length) {
    return KVSPACE_MISSING;
}

KVLangRuntime browser_runtime = {.kvspace = &store};
