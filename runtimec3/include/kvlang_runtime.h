#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *kvspace;
    struct RWKernelPage *pages;
    uint32_t active;
    struct KVLangDeviceMemory *device_memory;
} KVLangRuntime;

int checkrwkernel(KVLangRuntime *runtime, const char *name);
int loadrwkernel(KVLangRuntime *runtime, const char *artifact);
int unloadrwkernels(KVLangRuntime *runtime);

typedef struct {
    const char *function;
    int32_t coordinate;
} KVLangFailure;

typedef int (*KVLangBindOutput)(const void *, int, uint8_t, uint8_t *, uint64_t *);
typedef struct {
    const void *frame;
    KVLangBindOutput bind;
    const void *stack;
    uint32_t depth, row;
    int suspend;
    const uint8_t *implementation;
    uint16_t recovery;
    KVLangFailure *failure;
    struct KVLangTrace *trace;
} KVLangBindings;

int launchrwkernelbound(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, uint8_t *types,
                        const KVLangBindings *bindings);
int launchrwkerneltyped(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, uint8_t *types);
int launchrwkernelbatch(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, size_t rows);
int launchrwkernel(KVLangRuntime *runtime, const char *name,
                   const uint64_t *reads, uint16_t read_count,
                   uint64_t *writes, uint16_t write_count);
int createvthread(KVLangRuntime *runtime, const char *function, const uint64_t *reads,
                  uint16_t read_count, uint16_t write_count, uint64_t *identifier);
enum { KVLANG_DONE = 1, KVLANG_HOST = 2, KVLANG_BACKEDGE = 3, KVLANG_SUSPENDED = 4, KVLANG_DEVICE = 5 };
enum { KVLANG_ASSERTION_FAILED = -4096, KVLANG_LANGTYPE_MISMATCH = -4097, KVLANG_MISSING_ARTIFACT = -4099 };

typedef struct {
    char function[4096];
    int64_t ctime;
    uint32_t row;
} KVLangBackedge;

typedef struct {
    const uint8_t *data;
    size_t length;
} KVLangSlice;

int createvthreadbound(KVLangRuntime *runtime, const char *function,
                       const KVLangSlice *reads, uint16_t read_count,
                       const KVLangSlice *writes, uint16_t write_count, uint64_t *identifier);
typedef int (*KVLangEntryBinder)(void *context, int32_t column, KVLangSlice type, uint8_t flags, KVLangSlice path);
int createvthreadwithbinder(KVLangRuntime *runtime, const char *function, KVLangEntryBinder bind,
                            void *context, uint64_t *identifier);

typedef struct {
    KVLangSlice type;
    KVLangSlice body;
    uint8_t storage;
} KVLangSlot;

enum { KVLANG_PATH_CAPACITY = 4096 };

typedef struct {
    KVLangSlice path;
    uint8_t encoded[KVLANG_PATH_CAPACITY];
} KVLangBinding;

typedef struct KVLangDeviceMapping {
    struct KVLangDeviceMapping *next;
    const uint8_t *descriptor;
    void *address;
    size_t bytes;
    int device, writable;
} KVLangDeviceMapping;

typedef struct KVLangDeviceSnapshot {
    struct KVLangDeviceSnapshot *next;
    uint8_t data[KVLANG_PATH_CAPACITY + 256];
} KVLangDeviceSnapshot;

typedef struct KVLangDeviceMemory {
    KVLangDeviceMapping *mappings;
    KVLangDeviceSnapshot *snapshots, **cursor;
    KVLangSlice reclaimer;
    size_t allocation_size, descriptor_size;
    const uint8_t *descriptor;
    size_t bytes;
    int device, writable;
    int (*unmap)(struct KVLangDeviceMemory *memory);
    KVLangBinding key;
    char type[4096];
} KVLangDeviceMemory;

#ifdef KVLANG_CUDA_HOST
int kvlang_cuda_holder(const char *connection, bool statistics);
int kvlang_cuda_check(const char *connection, const char *key);
void kvlang_cuda_attach(KVLangRuntime *runtime, KVLangDeviceMemory *memory);
int kvlang_cuda_service(KVLangRuntime *runtime, const char *connection);
int kvlang_cuda_detach(KVLangRuntime *runtime);
#endif

struct kvspace_anchor;
int vthreadanchor(void *space, uint64_t identifier, struct kvspace_anchor *thread);
int yieldvthread(KVLangRuntime *runtime, uint64_t identifier);
int claimvthread(KVLangRuntime *runtime, uint64_t identifier);
int interruptvthread(KVLangRuntime *runtime, uint64_t identifier, int status);
typedef struct KVLangHostRequest KVLangHostRequest;
typedef int (*KVLangHostBinder)(void *context, KVLangHostRequest *request, KVLangSlice name, uint16_t reads, uint16_t writes);
int bindhostcall(KVLangRuntime *runtime, uint64_t identifier, KVLangHostBinder bind, void *context);
int bindhostoperand(KVLangHostRequest *request, int column, KVLangSlot *operand, KVLangBinding *binding);
int completehostcall(KVLangRuntime *runtime, uint64_t identifier, int status);
int runvthread(KVLangRuntime *runtime, uint64_t identifier);
int runvthreaduntilcall(KVLangRuntime *runtime, uint64_t identifier);
struct KVLangV9Compiler;
int compilevthreadloop(const struct KVLangV9Compiler *compiler, const KVLangBackedge *backedge);
int runvthreaduntilbackedge(KVLangRuntime *runtime, uint64_t identifier, KVLangBackedge *backedge);
int stepvthread(KVLangRuntime *runtime, uint64_t identifier);
int vthreaderrorlocation(KVLangRuntime *runtime, uint64_t identifier, char key[4096]);
int readvthreadresults(KVLangRuntime *runtime, uint64_t identifier, uint64_t *writes, uint16_t write_count);
int releasevthreaddevices(KVLangRuntime *runtime, uint64_t identifier);
int destroyvthread(KVLangRuntime *runtime, uint64_t identifier);
int interpretrwfunc(KVLangRuntime *runtime, const char *function,
                    const uint64_t *reads, uint16_t read_count,
                    uint64_t *writes, uint16_t write_count);

#ifdef __cplusplus
}
#endif
