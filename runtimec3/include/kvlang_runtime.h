#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *kvspace;
    struct RWKernel *kernels;
} KVLangRuntime;

int loadrwkernel(KVLangRuntime *runtime, const char *artifact);
void unloadrwkernels(KVLangRuntime *runtime);

int launchrwkernel(const KVLangRuntime *runtime, const char *name,
                   const uint64_t *reads, uint16_t read_count,
                   uint64_t *writes, uint16_t write_count);
int interpretrwfunc(const KVLangRuntime *runtime, const char *function,
                    const uint64_t *reads, uint16_t read_count,
                    uint64_t *writes, uint16_t write_count);

#ifdef __cplusplus
}
#endif
