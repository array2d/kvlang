#pragma once
#include <stdint.h>

typedef struct kvlangRuntime_t kvlangRuntime_t;

kvlangRuntime_t *kvlangRuntimeConnect(const char *dsn);
void kvlangRuntimeDisconnect(kvlangRuntime_t *rt);

int kvlangRuntimeExecutePc(kvlangRuntime_t *rt, const char *pc);

void *kvlangRuntimeKvspaceHandle(kvlangRuntime_t *rt);

char *kvlangRuntimeBootstrap(kvlangRuntime_t *rt, const char *funcname,
                             const char *const *args, int nargs);

int kvlangRuntimeExecuteVthread(kvlangRuntime_t *rt, const char *vid,
                                char **out_pc);

int kvlangRuntimeExecute(kvlangRuntime_t *rt, const char *funcname,
                         const char *const *args, int nargs, char **ret,
                         char *err, uint32_t err_cap);
