#pragma once
#include "runtime_internal.h"


typedef struct {
    char *
        descriptor;
    kvlangXvalue_t literal;
    char *type;
    int s1;
    int param_s1;
    bool is_literal;
    bool key_absolute;
} kvlangOperand_t;

typedef struct {
    char *opcode;
    int opcode_id;
    int nr, nw;
    kvlangOperand_t *cell;
    bool load_write_value;
    bool typed_core;
    uint32_t view_pack;
    bool is_def_rwir;
    int handler_id;
    const char *result_kind;
    uint32_t result_width;
    char *def_read_sig, *def_write_sig;
    int def_read_count, def_write_count, def_dynamic;
} kvlangCodeRow_t;

typedef struct {
    char *func_dir;
    kvlangCodeRow_t **rows;
    size_t rows_cap;
} kvlangFuncCode_t;

typedef struct kvlangBoundCell {
    char *key;
    char *type;
    kvspaceKeyOff off;
    kvlangXvalue_t *literal;
    bool pin;
    uint8_t view_state;
    union {
        struct { int tid; uint16_t len; } coerce;
        struct { uint16_t hits; uint16_t width; uint8_t kind; } view;
    };
    uint8_t *coerce_buf;
    int coerce_tid;
    uint16_t coerce_len;
    uint8_t *rview_bytes;
    uint32_t rview_len;
    uint16_t rview_hits;
    uint8_t rview_state;
} kvlangBoundCell_t;

typedef struct kvlangBodySlot {
    const char *key;
    const char *kind;
    uint32_t width;
    uint8_t kind_len;
    uint8_t *head;
    uint32_t headlen;
    uint8_t *body;
    uint32_t len;
    kvspaceKeyOff *off;
    kvspaceRef_t ref;
    bool ok;
    bool dead;
    bool reg;
    uint32_t bucket;
    struct kvlangBodySlot *next;
    kvlangBoundCell_t *rcell;
} kvlangBodySlot;

typedef struct {
    kvlangBodySlot slot;
    kvspaceViewToken_t token;
} kvlangReadViewSlot;

typedef struct {
    kvlangBoundCell_t *cell;
    int n;
    bool bound;
    bool has_pin;
    bool copy_plain;
    bool has_star_op;
    bool xv_same_slot;
    uint32_t reenter_gen;
    uint32_t star_rmask;
    uint32_t star_wmask;
    kvlangBodySlot *body;
    int jump_irseq[2];
    const uint8_t *xv_bytes;
    uint32_t xv_len;
    const uint8_t *xv_body;
    uint32_t xv_headlen;
    int xv_tid;
    int xv_elem_size;
    int32_t xv_ndim;
    int32_t xv_dims[X_MAX_NDIM];
    bool xv_is_ptr;
    uint8_t fk_state;
    uint8_t fk_op;
    uint32_t dyn_wmask;
    char **dyn_name;
} kvlangRowBind_t;

#define KVLANG_PARK_MAX_PARAMS 16
typedef struct kvlangParkedFrame {
    void *handle;
    char vtid[64];
    int depth;
    char frame_root[256];
    char stack_fr[256];
    char func_key[256];
    char func_dir[256];
    char entry_pc[256];
    char retpc_key[256];
    char retpc_val[256];
    kvspaceKeyOff retpc_ko;
    int nr, nw;
    char r_arg_key[KVLANG_PARK_MAX_PARAMS][256];
    char r_lit_key[KVLANG_PARK_MAX_PARAMS][256];
    char r_target[KVLANG_PARK_MAX_PARAMS][256];
    kvspaceKeyOff r_arg_ko[KVLANG_PARK_MAX_PARAMS];
    kvspaceKeyOff r_lit_ko[KVLANG_PARK_MAX_PARAMS];
    char w_arg_key[KVLANG_PARK_MAX_PARAMS][256];
    char w_target[KVLANG_PARK_MAX_PARAMS][256];
    kvspaceKeyOff w_arg_ko[KVLANG_PARK_MAX_PARAMS];
    uint32_t r_changed_mask;
    uint32_t w_changed_mask;
    bool warm;
    bool active;
} kvlangParkedFrame_t;

typedef struct {
    char *frame_root;
    kvlangFuncCode_t *code;
    kvlangRowBind_t *binds;
    size_t binds_cap;
    uint32_t epoch;
    uint32_t reenter_gen;
    kvlangParkedFrame_t *park;
    char *vkey;
    uint32_t lru;
} kvlangFrameCtx_t;

typedef struct {
    char **keys;
    kvlangFuncCode_t **vals;
    size_t cap, count;
} kvlangFuncCache_t;

void kvlangFuncCacheInit(kvlangFuncCache_t *c);
void kvlangFuncCacheFree(kvlangFuncCache_t *c);

kvlangFrameCtx_t *kvlangFrameCtxNew(kvlangFuncCache_t *c, const char *func_dir,
                                    const char *frame_root);
void kvlangFrameCtxFree(kvlangFrameCtx_t *ctx);
int kvlangFrameCtxReenter(kvspace_t *kv, kvlangFrameCtx_t *ctx,
                          uint32_t epoch);
int kvlangRowBindReenter(kvspace_t *kv, kvlangFrameCtx_t *ctx,
                         kvlangCodeRow_t *row, kvlangRowBind_t *b);
int kvlangRowBindDynWrites(kvspace_t *kv, const char *frame_root,
                           const kvlangCodeRow_t *row, kvlangRowBind_t *b,
                           kvlangParam_t *reads, kvlangParam_t *writes,
                           kvspaceKeyOff **write_offs, uint64_t dyn_pin_mask[2],
                           char *err, size_t err_cap);
void kvlangFrameCtxSync(kvlangFrameCtx_t *ctx, uint32_t epoch);

__attribute__((visibility("hidden"))) bool
kvlangBodyCapture(kvspace_t *kv, kvlangBodySlot *slot, const char *vthread_root,
                  kvspaceViewToken_t *tok);
__attribute__((visibility("hidden"))) bool
kvlangOperandViewPromote(kvspace_t *kv, kvlangBoundCell_t *cell,
                         const char *frame_root, uint8_t *d, uint32_t len);
__attribute__((visibility("hidden"))) int
kvlangFastRun(kvlangFrameCtx_t *ctx, int *irseq, kvspaceKeyOff *pc_off,
              kvspaceKeyOff *status_off, const char *prefix, int prefix_len,
              char *pc_out, size_t pc_out_cap);
__attribute__((visibility("hidden"))) bool
kvlangBodyAdopt(kvlangBodySlot *slot, const uint8_t *val, uint32_t len);
__attribute__((visibility("hidden"))) void kvlangBodyInvalidateAll(void);
__attribute__((visibility("hidden"))) bool
kvlangVthreadRootOfKey(const char *key, char *out, size_t cap);
__attribute__((visibility("hidden"))) void
kvlangBodySlotRelease(kvlangBodySlot *slot);
__attribute__((visibility("hidden"))) void
kvlangReadViewSlotFree(kvlangReadViewSlot *rs);
kvlangRowBind_t *kvlangFrameRow(kvspace_t *kv, kvlangFrameCtx_t *ctx, int s0,
                                kvlangCodeRow_t **row_out, char *err,
                                uint32_t err_cap);
