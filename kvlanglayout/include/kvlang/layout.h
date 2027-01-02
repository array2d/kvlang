#ifndef KVLANG_LAYOUT_H
#define KVLANG_LAYOUT_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    KVLANG_PARAMETER_OPTIONAL = 1,
    KVLANG_PARAMETER_READ_WRITE = 2,
    KVLANG_PARAMETER_POINTER = 4,
    KVLANG_PARAMETER_REQUIRED_READ = 8,
    KVLANG_PARAMETER_VARIADIC_INPUT = 16,
    KVLANG_PARAMETER_WRITTEN_FIRST = KVLANG_PARAMETER_READ_WRITE | 16,
    KVLANG_PARAMETER_CONDITIONAL_WRITE = 128
};

static inline int kvlangParameterReadsEntry(uint8_t flags) {
    return (flags & KVLANG_PARAMETER_WRITTEN_FIRST) == KVLANG_PARAMETER_READ_WRITE;
}

typedef struct LayoutLibrary LayoutLibrary;
typedef void (*KVLangSourceVisitor)(void *context, uint32_t row, int32_t column,
                                   const char *name, size_t name_length,
                                   const char *langtype, size_t langtype_length,
                                   uint64_t bits, int32_t line, int32_t offset,
                                   const char *characters, size_t character_bytes);

LayoutLibrary *kvlangLayoutOpenLibrary(const char *connection, void **space);
void *kvlangLayoutSpace(const LayoutLibrary *library);
void kvlangLayoutCloseLibrary(LayoutLibrary *library);
int kvlangLayoutPublishDefinition(LayoutLibrary *library, const char *name, const char *source,
                                  char *error, uint32_t capacity);
int kvlangLayoutVisitFunction(LayoutLibrary *library, const char *name, void *context,
                              KVLangSourceVisitor emit, char *error, uint32_t capacity);
int kvlangLayoutVisitSource(LayoutLibrary *library, const char *name, const char *source,
                            size_t length, void *context, KVLangSourceVisitor emit,
                            char *error, uint32_t capacity);
int kvlangLayoutCode(const char *source, const char *connection, char *entry,
                     uint32_t entry_capacity, char *error, uint32_t capacity);
int kvlangLayoutIntoLibrary(LayoutLibrary *library, const uint8_t *path, size_t length,
                            const char *source, char *entry, uint32_t entry_capacity,
                            char *error, uint32_t capacity);
int kvlangLayoutPrintstack(uint64_t vid, const char *connection, char *output,
                           uint32_t output_capacity, char *error, uint32_t capacity);

typedef size_t (*KVLangTypeParent)(const void *context, const uint8_t *name, size_t length, const uint8_t **parent);
int kvlangLayoutCanReinterpret(const void *context, KVLangTypeParent parent,
                                const uint8_t *source, size_t source_length,
                                const uint8_t *target, size_t target_length, const uint8_t *body, uint32_t body_length);
int kvlangLayoutValueSize(const void *context, KVLangTypeParent parent, const uint8_t *actual, size_t length,
                          uint64_t *bits, uint32_t *bytes);
typedef bool (*KVLangParentVisitor)(void *context, const uint8_t *name, size_t length, const uint8_t *parent, size_t size);
enum { KVLANG_READ_PROVEN, KVLANG_READ_BODY_LENGTH, KVLANG_READ_PACKED_BITS };
int kvlangLayoutReadConstraint(const LayoutLibrary *library, const char *declared, const char *actual, uint64_t *required,
                               void *context, KVLangParentVisitor visit);
int kvlangLayoutAcceptsRead(const void *context, KVLangTypeParent parent,
                            const uint8_t *declared, size_t declared_length,
                            const uint8_t *actual, size_t actual_length,
                            const uint64_t *inline_bytes);
int kvlangLayoutDefineRwkernel(const char *dsn, const char *opcode,
                           const char *const *read_langtypes, uint32_t read_count,
                           const char *const *write_langtypes, uint32_t write_count,
                           const uint8_t *read_flags, const uint8_t *write_flags,
                           int variadic, char *err, uint32_t err_cap);

#ifdef __cplusplus
}
#endif

#endif
