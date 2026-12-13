#ifndef RUNTIMEC_RUNTIME_ADDRBUF_H
#define RUNTIMEC_RUNTIME_ADDRBUF_H


#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RUNTIMEC_ADDRBUF_CAPACITY 1024U

typedef struct runtimec_addrbuf {
    uint32_t count;
    uint64_t addresses[RUNTIMEC_ADDRBUF_CAPACITY];
} runtimec_addrbuf_t;

void runtimec_addrbuf_initialize(runtimec_addrbuf_t *buffer);

uint32_t runtimec_addrbuf_mark(const runtimec_addrbuf_t *buffer);

void runtimec_addrbuf_push(runtimec_addrbuf_t *buffer, uint64_t address);

void runtimec_addrbuf_release(runtimec_addrbuf_t *buffer, uint32_t mark);

uint64_t runtimec_addrbuf_address(const runtimec_addrbuf_t *buffer,
                                  uint32_t mark, uint32_t index);

#ifdef __cplusplus
}
#endif

#endif
