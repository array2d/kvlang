#include "xvaluebodyview.h"
#include "func_code.h"

__attribute__((visibility("hidden"))) int
kvlangXvalueBodyViewBind(kvspace_t *kv, kvspaceKeyOff *ko,
                       kvspaceXvalueBodyView_t *view) {
    if (!kv || !ko || !view || !ko->key || !ko->resolved)
        return -1;
    return kvspaceXvalueBodyView(kv->handle, &ko->off, ko->key, view);
}

__attribute__((visibility("hidden"))) bool
kvlangStatusXvalueBodyViewRead(const kvspaceXvalueBodyView_t *view, char *out,
                          size_t cap) {
    if (!view || !view->head || !out || cap == 0)
        return false;
    if (view->headlen < KVSPACE_XVALUE_HEAD_LEN ||
        xh_storetype(view->head) != KVSPACE_XVALUE_ST_SLACK ||
        xh_ptr(view->head) != KVSPACE_XVALUE_PTR_INLINE)
        return false;
    uint64_t n = xh_len(view->head);
    if (n > view->body_cap || n + 1 > cap)
        return false;
    memcpy(out, view->body, (size_t)n);
    out[n] = 0;
    return true;
}


#define PC_FIXED_CAP KV_KEY_MAX

__attribute__((visibility("hidden"))) void
kvlangPcViewInit(kvlangPcViewState *st) {
    memset(st, 0, sizeof *st);
}

static bool pc_view_adopt(kvlangPcViewState *st, kvspace_t *kv,
                          kvspaceKeyOff *ko) {
    kvspaceXvalueBodyView_t nv;
    if (kvspaceXvalueBodyView(kv->handle, &ko->off, ko->key, &nv) != 0)
        return false;
    if (!nv.head || nv.headlen != KVSPACE_XVALUE_HEAD_LEN ||
        nv.body_cap < PC_FIXED_CAP ||
        xh_storetype(nv.head) != KVSPACE_XVALUE_ST_SLACK ||
        xh_ptr(nv.head) != KVSPACE_XVALUE_PTR_INLINE)
        return false;
    uint64_t a = xh_len(nv.head);
    if (a + 2 > nv.body_cap || nv.body[a] != 2 || nv.body[a + 1] != 0)
        return false;
    st->view = nv;
    return true;
}

static int pc_fallback(kvlangPcViewState *st) {
    st->fallback = true;
    kvlangPcCacheInvalidate();
    return 0;
}

static bool pc_fixed_init(kvlangFrame_t *f, kvspaceKeyOff *ko, const char *pc,
                          uint32_t len, kvlangPcViewState *st) {
    if ((uint64_t)len + 2 > PC_FIXED_CAP)
        return false;
    uint8_t *body = NULL;
    char err[256];
    if (kvspaceWriteNewPlace(f->kvspace->handle, ko->key, KVSPACE_REF_INLINE,
                             KVSPACE_STORETYPE_SLACK,
                             PC_FIXED_CAP, PC_FIXED_CAP, "", &body, err,
                             sizeof err) != 0 ||
        !body)
        return false;
    kvlangPcCacheInvalidate();
    if (kvspaceResolveRef(f->kvspace->handle, ko->key, &ko->off) != 0)
        return false;
    ko->resolved = true;
    kvspaceXvalueBodyView_t nv;
    if (kvspaceXvalueBodyView(f->kvspace->handle, &ko->off, ko->key, &nv) != 0 ||
        !nv.head || nv.headlen != KVSPACE_XVALUE_HEAD_LEN ||
        nv.body_cap < PC_FIXED_CAP)
        return false;
    memcpy(nv.body, pc, len);
    nv.body[len] = 2;
    nv.body[len + 1] = 0;
    kvspaceXvalueHead hd = {
        .storetype = KVSPACE_XVALUE_ST_SLACK,
        .ptr = KVSPACE_XVALUE_PTR_INLINE,
    };
    kvspaceXvalueHeadSetLen(&hd, len);
    memcpy(nv.head, &hd, sizeof hd);
    return pc_view_adopt(st, f->kvspace, ko);
}

__attribute__((visibility("hidden"))) int
kvlangPcViewWrite(kvlangFrame_t *f, kvspaceKeyOff *ko, const char *pc,
                      uint32_t len) {
    kvlangPcViewState *st = f->pc_view_state;
    if (!st || st->fallback || !f->kvspace->shm)
        return 0;
    if (!st->ready) {
        if (ko->resolved && pc_view_adopt(st, f->kvspace, ko)) {
            st->ready = true;
        } else {
            if (!pc_fixed_init(f, ko, pc, len, st))
                return pc_fallback(st);
            st->ready = true;
            return 1;
        }
    }
    if ((uint64_t)len + 2 > st->view.body_cap)
        return pc_fallback(st);
    if ((++st->recheck & 127u) == 0) {
        if (kvspaceResolveRef(f->kvspace->handle, ko->key, &ko->off) != 0 ||
            !pc_view_adopt(st, f->kvspace, ko))
            return pc_fallback(st);
    }
    uint8_t *h = st->view.head;
    uint64_t old_len = xh_len(h);
    if (xh_storetype(h) != KVSPACE_XVALUE_ST_SLACK ||
        xh_ptr(h) != KVSPACE_XVALUE_PTR_INLINE ||
        old_len + 2 > st->view.body_cap ||
        st->view.body[old_len] != 2 || st->view.body[old_len + 1] != 0)
        return pc_fallback(st);
    memcpy(st->view.body, pc, len);
    st->view.body[len] = 2;
    st->view.body[len + 1] = 0;
    kvspaceXvalueHead hd = {
        .storetype = KVSPACE_XVALUE_ST_SLACK,
        .ptr = KVSPACE_XVALUE_PTR_INLINE,
    };
    kvspaceXvalueHeadSetLen(&hd, len);
    memcpy(h, &hd, sizeof hd);
    return 1;
}



#ifdef KV_COUNT
unsigned long kvCReadViewProm, kvCReadViewDemote, kvCReadViewHit;
#endif

static bool rv_promote(kvspace_t *kv, kvlangBoundCell_t *cell) {
    kvlangReadViewSlot *rs = calloc(1, sizeof *rs);
    if (!rs)
        return false;
    kvlangBodySlot *slot = &rs->slot;
    slot->key = cell->key;
    slot->kind = kvlangLangtypeKind(cell->view.kind);
    slot->kind_len = slot->kind ? (uint8_t)strlen(slot->kind) : 0;
    slot->width = cell->view.width;
    slot->off = &cell->off;
    char root[KV_KEY_MAX];
    if (!slot->kind || !slot->kind[0] || !slot->width ||
        !kvlangVthreadRootOfKey(cell->key, root, sizeof root) ||
        !kvlangBodyCapture(kv, slot, root, &rs->token)) {
        kvlangReadViewSlotFree(rs);
        return false;
    }
    slot->ref = cell->off.off;
    cell->off.fast = slot;
#ifdef KV_COUNT
    kvCReadViewProm++;
#endif
    cell->view.hits = KV_READ_VIEW_RECHECK;
    cell->view_state = 2;
    return true;
}

static void rv_demote(kvlangBoundCell_t *cell) {
#ifdef KV_COUNT
    kvCReadViewDemote++;
#endif
    kvlangReadViewSlotFree((kvlangReadViewSlot *)cell->off.fast);
    cell->off.fast = NULL;
    cell->view.hits = 0;
    cell->view_state = 1;
}

static bool rv_recheck(kvspace_t *kv, kvlangBoundCell_t *cell) {
    kvlangReadViewSlot *rs = (kvlangReadViewSlot *)cell->off.fast;
    int rc = kvspaceViewCheck(kv->handle, &rs->token);
    if (rc == 0)
        return true;
    if (rc != 1)
        return false;
    if (kvspaceViewRefresh(kv->handle, &rs->token, cell->key) != 0)
        return false;
    uint32_t tcap =
        rs->token.cap > UINT32_MAX ? UINT32_MAX : (uint32_t)rs->token.cap;
    if (!kvlangBodyAdopt(&rs->slot, rs->token.head, tcap))
        return false;
    return true;
}

__attribute__((visibility("hidden"))) void
kvlangViewAckNow(kvspace_t *kv) {
    static uint32_t ack_epoch;
    if (!kv || !kv->shm || !kv->handle)
        return;
    for (;;) {
        uint32_t ep = ack_epoch;
        int rc = kvspaceViewAck(kv->handle, &ep);
        if (rc == 0) {
            ack_epoch = ep;
            return;
        }
        if (rc != 1)
            return;
        ack_epoch = ep;
    }
}

__attribute__((visibility("hidden"))) void
kvlangViewQuiesce(kvspace_t *kv) {
    static uint32_t view_epoch;
    if (!kv || !kv->shm || !kv->handle)
        return;
    for (;;) {
        uint32_t ep = view_epoch;
        int rc = kvspaceViewAck(kv->handle, &ep);
        if (rc == 0) {
            view_epoch = ep;
            return;
        }
        if (rc != 1)
            return;
        kvlangBodyInvalidateAll();
        view_epoch = ep;
    }
}

__attribute__((visibility("hidden"))) int
kvlangReadViewTry(kvspace_t *kv, struct kvlangBoundCell *cell, uint32_t pack,
                  kvlangXvalue_t *out) {
    if (!kv || !kv->shm)
        return 0;
    switch (cell->view_state) {
    case 3:
        return 0;
    case 0:
        cell->view.kind = (uint8_t)(pack & 0xffu);
        cell->view.width = (uint16_t)(pack >> 8);
        cell->view_state = 1;
        cell->view.hits = 0;
    case 1:
        if (++cell->view.hits < KV_READ_VIEW_N)
            return 0;
        if (!rv_promote(kv, cell)) {
            cell->view.hits = 0;
            return 0;
        }
        break;
    case 2:
        break;
    default:
        cell->view_state = 3;
        return 0;
    }
    kvlangBodySlot *s = (kvlangBodySlot *)cell->off.fast;
    if (!s || !s->ok || !s->head || !s->headlen) {
        if (s)
            rv_demote(cell);
        else
            cell->view_state = 1;
        return 0;
    }
    if (--cell->view.hits == 0) {
        cell->view.hits = KV_READ_VIEW_RECHECK;
        if (!rv_recheck(kv, cell)) {
            rv_demote(cell);
            return 0;
        }
    }
#ifdef KV_COUNT
    kvCReadViewHit++;
#endif
#ifdef KV_DEBUG_TYPES
    {
        kvlangReadViewSlot *rs = (kvlangReadViewSlot *)s;
        uint32_t cap =
            rs->token.cap > UINT32_MAX ? UINT32_MAX : (uint32_t)rs->token.cap;
        kvlangXvalueSetWire(out, s->head, cap);
    }
#else
    out->bytes = s->head;
    out->length = s->headlen + s->width;
#endif
    return 1;
}
