#pragma once

#include "runtime_internal.h"

int kvlangXvalueBodyViewBind(kvspace_t *kv, kvspaceKeyOff *ko,
                       kvspaceXvalueBodyView_t *view);

bool kvlangStatusXvalueBodyViewRead(const kvspaceXvalueBodyView_t *view, char *out,
                          size_t cap);

#ifndef KV_READ_VIEW_N
#define KV_READ_VIEW_N 8
#endif
#ifndef KV_READ_VIEW_RECHECK
#define KV_READ_VIEW_RECHECK 512
#endif

__attribute__((visibility("hidden"))) void kvlangViewQuiesce(kvspace_t *kv);
__attribute__((visibility("hidden"))) void kvlangViewAckNow(kvspace_t *kv);

struct kvlangBoundCell;
__attribute__((visibility("hidden"))) int
kvlangReadViewTry(kvspace_t *kv, struct kvlangBoundCell *cell, uint32_t pack,
                  kvlangXvalue_t *out);

typedef struct {
    kvspaceXvalueBodyView_t view;
    bool ready;
    bool fallback;
    unsigned recheck;
} kvlangPcViewState;

void kvlangPcViewInit(kvlangPcViewState *st);

int kvlangPcViewWrite(kvlangFrame_t *f, kvspaceKeyOff *ko, const char *pc,
                      uint32_t len);
