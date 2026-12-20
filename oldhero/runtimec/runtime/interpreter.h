#ifndef RUNTIMEC_RUNTIME_INTERPRETER_H
#define RUNTIMEC_RUNTIME_INTERPRETER_H


#include <stdint.h>

#include "runtime/addrbuf.h"
#include "vthread/vthread.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct runtimec_runtime {
    void *kvspace_handler;
    runtimec_addrbuf_t addrbuf;
} runtimec_runtime_t;

void runtimec_runtime_create(runtimec_runtime_t *runtime,
                             void *kvspace_handler);

void runtimec_interpreter_run(runtimec_runtime_t *runtime,
                              const char *vthread_identifier);

#ifdef __cplusplus
}
#endif

#endif
