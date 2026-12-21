#include "func_code.h"
#include "xvaluebodyview.h"
#include "kvcpu_internal.h"

__attribute__((noinline)) static void row_template(
    kvlangRwirInst_t *inst, kvlangParam_t *reads, kvlangParam_t *writes,
    kvspaceKeyOff **write_offs, kvlangCodeRow_t *row, kvlangRowBind_t *bind) {
    for (int i = 0; i < row->nr; i++) {
        kvlangParam_t *p = &reads[i];
        kvlangBoundCell_t *c = &bind->cell[i];
        p->name = c->key;
        p->type = c->type;
        p->is_address = !c->literal;
        kvlangXvalueZero(&p->value);
    }
    for (int j = 0; j < row->nw; j++) {
        kvlangParam_t *p = &writes[j];
        kvlangBoundCell_t *c = &bind->cell[row->nr + j];
        p->name = c->key;
        p->type = c->type;
        p->is_address = true;
        kvlangXvalueZero(&p->value);
        write_offs[j] = &c->off;
    }
    inst->opcode = row->opcode;
    inst->opcode_id = row->opcode_id;
    inst->typed_core = row->typed_core;
    inst->read_count = row->nr;
    inst->write_count = row->nw;
    inst->write_offs = row->nw ? write_offs : NULL;
}

static int execute_error(kvspace_t *kv, const char *vtid, const char *pc,
                         const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    kvlangVthreadSetError(kv, vtid, pc, msg);
    return -1;
}

static int execute_yield(char **out_pc, char *next_pc) {
    if (out_pc)
        *out_pc = next_pc;
    else
        free(next_pc);
    return 1;
}

static inline bool rview_scalar(const uint8_t *d) {
    return d && xh_storetype(d) == KVSPACE_XVALUE_ST_SHORT &&
           xh_ptr(d) == KVSPACE_XVALUE_PTR_INLINE;
}

static int operand_load(kvspace_t *kv, kvlangBoundCell_t *cell, uint32_t pack,
                        kvlangXvalue_t *out) {
    kvlangXvalueZero(out);
    if (pack != 0 && kvlangReadViewTry(kv, cell, pack, out))
        return 0;
    kvspaceKeyOff *ko = &cell->off;
    if (cell->rview_state == 1) {
        if ((++cell->rview_hits & 127u) != 0 &&
            rview_scalar(cell->rview_bytes)) {
            out->bytes = cell->rview_bytes;
            out->length = cell->rview_len;
        } else {
            uint8_t *d = NULL;
            uint32_t len = 0;
            if (kvspaceGetByRef(kv->handle, &ko->off, cell->key, &d, &len) != 0)
                return -1;
            if (d == cell->rview_bytes && len == cell->rview_len &&
                rview_scalar(d)) {
                out->bytes = d;
                out->length = len;
            } else {
                cell->rview_bytes = NULL;
                cell->rview_len = 0;
                cell->rview_hits = 0;
                cell->rview_state = 2;
                if (d && len > 0) {
                    out->bytes = d;
                    out->length = len;
                }
            }
        }
    } else if (ko->resolved) {
        uint8_t *d = NULL;
        uint32_t len = 0;
        if (kvspaceGetByRef(kv->handle, &ko->off, cell->key, &d, &len) != 0)
            return -1;
        if (d && len > 0) {
            out->bytes = d;
            out->length = len;
            if (cell->rview_state == 0 && ++cell->rview_hits >= 8)
                kvlangOperandViewPromote(kv, cell, cell->key, d, len);
        }
    } else {
        if (kvlangKvspaceGetOne(kv, cell->key, out) != 0)
            return -1;
        if (kvspaceResolveRef(kv->handle, cell->key, &ko->off) == 0)
            ko->resolved = true;
    }
#ifdef KV_DEBUG_TYPES
    kvlangXvalueLangtypeFromWire(out);
#else
    if (pack == 0)
        kvlangXvalueLangtypeFromWire(out);
#endif
    if (pack == 0 && cell->coerce.tid && cell->type && out->bytes &&
        out->length &&
        (xh_langtype_len_of(out) != cell->coerce.len ||
         memcmp(xh_langtype_of(out), cell->type, cell->coerce.len) != 0)) {
        if (!cell->coerce_buf)
            cell->coerce_buf = malloc(64);
        if (!cell->coerce_buf)
            kvlangDie("out of memory coercing typed operand");
        kvlangXvalue_t cv;
        if (kvlangXvalueCoerce(cell->type, out, cell->coerce_buf, 64, &cv) != 0)
            return -2;
        *out = cv;
    }
    return 0;
}

static void pinned_free(kvlangRowBind_t *bind, int nr, kvlangParam_t *reads,
                        const uint64_t dyn_pin_mask[2]) {
    if (!bind->has_pin && !dyn_pin_mask[0] && !dyn_pin_mask[1])
        return;
    for (int i = 0; i < nr; i++) {
        bool dyn_p = i < MAX_PARAMS &&
                     ((dyn_pin_mask[i >> 6] >> (i & 63)) & 1ULL) != 0;
        if (bind->cell[i].pin || dyn_p)
            kvlangXvalueFree(&reads[i].value);
    }
}

#ifdef KV_COUNT
static void count_report(void) {
    if (!getenv("KV_COUNT"))
        return;
    fprintf(stderr,
            "COUNT spec=%lu gen=%lu narrow=%lu cmp=%lu body_fast=%lu "
            "body_fallback=%lu body_cells_max=%lu cap_try=%lu cap_ok=%lu "
            "rv_prom=%lu rv_demote=%lu rv_hit=%lu\n",
            kvCSpec, kvCGen, kvCNarrow, kvCCompare, kvCBodyFast,
            kvCBodyFallback, kvCBodyCellsMax, kvCBodyCapAttempt,
            kvCBodyCapOk, kvCReadViewProm, kvCReadViewDemote,
            kvCReadViewHit);
}
#define COUNT_REPORT() count_report()
#else
#define COUNT_REPORT() do {} while (0)
#endif

__attribute__((noinline)) static bool
frame_func_dir_buf(kvspace_t *kv, const char *frame_root, char *out,
                   size_t cap) {
    char stk[KV_KEY_MAX], key[KV_KEY_MAX];
    if (!kvlangKeytreeStackBuffer(frame_root, stk, sizeof stk))
        return false;
    kvlangKeyFormat(key, sizeof key, "%s%s", stk, SEG_LIB);
    kvlangXvalue_t v;
    kvlangXvalueZero(&v);
    kvlangKvspaceGetOne(kv, key, &v);
    if (kvlangXvalueNone(&v) ||
        !(kvlangXvalueKindIs(&v, KVSPACE_KIND_CHAR_UTF8) ||
          (v.langtype_len == 0 &&
           xh_storetype(v.bytes) == KVSPACE_XVALUE_ST_SLACK &&
           xh_ptr(v.bytes) == KVSPACE_XVALUE_PTR_INLINE)))
        return false;
    const char *src = (const char *)xh_body(v.bytes);
    size_t n = (size_t)xh_content_len(v.bytes);
    while (n > 0 && src[n - 1] == '/')
        n--;
    if (n == 0 || n + 2 > cap)
        return false;
    memcpy(out, src, n);
    out[n] = '/';
    out[n + 1] = 0;
    return true;
}

#define FCTX_VARIANTS 4

static void fctx_pool_free(kvlangFrameCtx_t **pool) {
    for (size_t i = 0; i < (size_t)(MAX_STACK_DEPTH + 1) * FCTX_VARIANTS; i++)
        kvlangFrameCtxFree(pool[i]);
    free(pool);
}

static bool park_vkey(const kvlangParkedFrame_t *pf, const char *fdir,
                      char *out, size_t cap) {
    size_t n = 0;
    const char *parts[1 + 2 * KVLANG_PARK_MAX_PARAMS];
    int np = 0;
    parts[np++] = fdir;
    for (int i = 0; i < pf->nr && i < KVLANG_PARK_MAX_PARAMS; i++)
        parts[np++] = pf->r_target[i];
    for (int i = 0; i < pf->nw && i < KVLANG_PARK_MAX_PARAMS; i++)
        parts[np++] = pf->w_target[i];
    for (int k = 0; k < np; k++) {
        size_t l = strlen(parts[k]);
        if (n + l + 2 > cap)
            return false;
        memcpy(out + n, parts[k], l);
        n += l;
        out[n++] = '\x1f';
    }
    out[n] = 0;
    return true;
}

__attribute__((noinline)) static int
switch_frame_ctx(kvspace_t *kv, const char *vtid, const char *cur,
                 const char *cur_frame, int depth, int last_depth,
                 uint32_t addr_epoch, kvlangFuncCache_t *fcache,
                 kvlangFrameCtx_t **fctx, kvlangFrameCtx_t **pool) {
    static __thread uint32_t lru_clock;
    kvlangParkedFrame_t *pf = kvlangParkedFrameGet(kv, vtid, depth);
    if (depth <= last_depth && fctx[depth] &&
        strcmp(fctx[depth]->frame_root, cur_frame) == 0) {
        fctx[depth]->park = pf;
        return 0;
    }
    char fdir[KV_KEY_MAX];
    const char *fdir_p = (pf && pf->func_dir[0]) ? pf->func_dir : NULL;
    if (!fdir_p) {
        if (!frame_func_dir_buf(kv, cur_frame, fdir, sizeof fdir))
            return execute_error(kv, vtid, cur,
                                 "RuntimeError: frame has no ‥lib: %s",
                                 cur_frame);
        fdir_p = fdir;
    }
    kvlangFrameCtx_t **slots = &pool[(size_t)depth * FCTX_VARIANTS];
    char vk[2048];
    const bool use_vk = pf && pf->warm && park_vkey(pf, fdir_p, vk, sizeof vk);
    int victim = 0;
    for (int i = 0; i < FCTX_VARIANTS; i++) {
        kvlangFrameCtx_t *c = slots[i];
        if (!c) {
            if (slots[victim])
                victim = i;
            continue;
        }
        if (slots[victim] && c->lru < slots[victim]->lru)
            victim = i;
        if (strcmp(c->frame_root, cur_frame) != 0 ||
            strcmp(c->code->func_dir, fdir_p) != 0)
            continue;
        if (use_vk ? (!c->vkey || strcmp(c->vkey, vk) != 0) : c->vkey != NULL)
            continue;
        c->park = pf;
        if (depth > last_depth || fctx[depth] != c)
            kvlangFrameCtxReenter(kv, c, addr_epoch);
        c->lru = ++lru_clock;
        fctx[depth] = c;
        return 0;
    }
    kvlangFrameCtxFree(slots[victim]);
    kvlangFrameCtx_t *c = kvlangFrameCtxNew(fcache, fdir_p, cur_frame);
    c->park = pf;
    c->vkey = use_vk ? strdup(vk) : NULL;
    c->lru = ++lru_clock;
    slots[victim] = c;
    fctx[depth] = c;
    return 0;
}

__attribute__((aligned(64))) int kvlangKvcpuExecuteMode(kvspace_t *kv, const char *pc, kvmode_t mode,
                           char **out_pc) {
    if (out_pc)
        *out_pc = NULL;
    char vtid_b[KV_KEY_MAX];
    const char *vtid = kvlangKeytreeVthreadIdFromPc(pc, vtid_b, sizeof vtid_b);
    if (vtid[0] == 0) {
        return -1;
    }

    char pc_key[KV_KEY_MAX], st_key[KV_KEY_MAX];
    char cur_b[KV_KEY_MAX] __attribute__((aligned(4096)));
    char status_b[KV_KEY_MAX] __attribute__((aligned(4096)));
    char fb_b[2][KV_KEY_MAX] __attribute__((aligned(4096)));
    int fb_i = 0;
    bool have_fb = false;
    kvlangKeytreeVthreadPc(vtid, pc_key, sizeof pc_key);
    kvlangKeytreeVthreadStatus(vtid, st_key, sizeof st_key);
    kvspaceKeyOff pc_off, status_off;
    kvspaceKeyOffBind(&pc_off, kv, pc_key);
    kvspaceKeyOffBind(&status_off, kv, st_key);
    kvspaceXvalueBodyView_t status_view;
    bool status_view_ok = false;
    bool status_view_final = false;
    unsigned status_recheck = 0;
    if (!kv->xvaluebodyview_unsupported) {
        int svr = kvlangXvalueBodyViewBind(kv, &status_off, &status_view);
        if (svr == 0)
            status_view_ok = true;
        else if (svr == -2)
            kv->xvaluebodyview_unsupported = true;
    }
    char fr_stk[KV_KEY_MAX];
    const char *cur_frame = NULL;
    kvlangParam_t *reads = malloc(sizeof *reads * MAX_PARAMS);
    kvlangParam_t *writes = malloc(sizeof *writes * MAX_PARAMS);
    kvspaceKeyOff *write_offs[MAX_PARAMS];
    if (!reads || !writes)
        kvlangDie("out of memory allocating operand views");

    kvlangFuncCache_t fcache;
    kvlangFuncCacheInit(&fcache);
    kvlangFrameCtx_t *fctx[MAX_STACK_DEPTH + 1] = {0};
    kvlangFrameCtx_t **fpool =
        calloc((size_t)(MAX_STACK_DEPTH + 1) * FCTX_VARIANTS, sizeof *fpool);
    if (!fpool)
        kvlangDie("out of memory allocating frame contexts");
    uint32_t addr_epoch = 0;
    int last_depth = 0;
    int cursor_depth = 0;
    bool cursor_ok = false;
    kvlangExecCursor cursor = {0, true};

    kvlangCodeRow_t *row = NULL;
    kvlangRowBind_t *bind = NULL;
    kvlangCodeRow_t *tpl_row = NULL;
    kvlangRowBind_t *tpl_bind = NULL;
    kvlangRwirInst_t inst;
    memset(&inst, 0, sizeof inst);
    inst.reads = reads;
    inst.writes = writes;
    inst.write_offs = write_offs;
    kvlangPcViewState pc_view;
    kvlangPcViewInit(&pc_view);
    kvlangFrame_t f;
    memset(&f, 0, sizeof f);
    f.kvspace = kv;
    f.vthread_id = vtid;
    f.instruction = &inst;
    f.addr_epoch = &addr_epoch;
    f.pc_out_cap = sizeof fb_b[0];
    f.pc_off = &pc_off;
    f.status_off = &status_off;
    f.mode = (int)mode;
    f.out_pc = out_pc;
    f.cursor = &cursor;
    f.pc_view_state = &pc_view;

    const kvlangRwirCap *caps = kvlangRwirCaps();
#ifdef KV_DEBUG_TYPES
    const bool fast_on = false;
#else
    const char *nofast = getenv("KVLANG_NOFAST");
    const bool fast_on =
        kv->shm && !kvlangLogDebugOn && !(nofast && nofast[0] && nofast[0] != '0');
#endif
    int rc = 0;
    uint32_t qops = 0;
    for (;;) {
        if (kv->shm && !(++qops & 63))
            kvlangViewQuiesce(kv);
        if (!have_fb &&
            (!kvspaceKeyOffRead(&pc_off, cur_b, sizeof cur_b) || !cur_b[0])) {
            rc = -1;
            break;
        }
        const char *cur = have_fb ? fb_b[fb_i] : cur_b;
        have_fb = false;
        bool have_status = false;
        if (status_view_ok && ((++status_recheck & 127u) == 0)) {
            kvspaceKeyOffBind(&status_off, kv, status_off.key);
            kvspaceXvalueBodyView_t nv;
            int nr = kvlangXvalueBodyViewBind(kv, &status_off, &nv);
            if (nr == 0)
                status_view = nv;
            else {
                status_view_ok = false;
                if (nr == -2)
                    kv->xvaluebodyview_unsupported = true;
            }
        }
        if (status_view_ok) {
            have_status =
                kvlangStatusXvalueBodyViewRead(&status_view, status_b, sizeof status_b);
            if (!have_status) {
                status_view_ok = false;
                if (!status_view_final) {
                    status_view_final = true;
                    kvspaceKeyOffBind(&status_off, kv, status_off.key);
                    int r = kvlangXvalueBodyViewBind(kv, &status_off, &status_view);
                    if (r == 0) {
                        status_view_ok = true;
                        have_status = kvlangStatusXvalueBodyViewRead(
                            &status_view, status_b, sizeof status_b);
                    } else if (r == -2) {
                        kv->xvaluebodyview_unsupported = true;
                    }
                }
            }
        }
        if (!have_status) {
            if (!kvspaceKeyOffRead(&status_off, status_b, sizeof status_b))
                break;
            if (!status_view_final && !kv->xvaluebodyview_unsupported) {
                status_view_final = true;
                kvspaceKeyOffBind(&status_off, kv, status_off.key);
                int r = kvlangXvalueBodyViewBind(kv, &status_off, &status_view);
                if (r == 0)
                    status_view_ok = true;
                else if (r == -2)
                    kv->xvaluebodyview_unsupported = true;
            }
        }
        const char *status = status_b;
        if (strcmp(status, "running") != 0 && strcmp(status, "init") != 0 &&
            strcmp(status, "wait") != 0) {
            break;
        }

        int depth;
        int irseq;
        if (!cursor_ok) {
            depth = kvlangKeytreeFrameNum(cur);
            if (depth > MAX_STACK_DEPTH) {
                rc = execute_error(kv, vtid, cur,
                                   "RecursionError: stack overflow: depth=%d pc=%s",
                                   depth, cur);
                break;
            }
            if (depth != last_depth) {
                if (!kvlangKeytreeFrameRootBuffer(cur, fr_stk, sizeof fr_stk)) {
                    rc = execute_error(kv, vtid, cur,
                                       "RuntimeError: invalid pc: %s", cur);
                    break;
                }
                cur_frame = fr_stk;
                tpl_bind = NULL;
                tpl_row = NULL;
                if (switch_frame_ctx(kv, vtid, cur, cur_frame, depth,
                                     last_depth, addr_epoch, &fcache,
                                     fctx, fpool) != 0) {
                    rc = -1;
                    break;
                }
                last_depth = depth;
            }
            cursor_depth = depth;
            const char *lastc = NULL;
            for (const char *p = cur; (p = strstr(p, "/[")) != NULL; p += 2)
                lastc = p;
            cursor.irseq = lastc ? kvlangRwirExtractAddress(lastc + 1) : 0;
            size_t plen = lastc ? (size_t)(lastc - cur) + 1 : 0;
            if (plen < sizeof cursor.prefix) {
                memcpy(cursor.prefix, cur, plen);
                cursor.prefix_len = (int)plen;
                cursor.prefix_ok = true;
            } else {
                cursor.prefix_ok = false;
            }
            cursor_ok = true;
        }
        depth = cursor_depth;
        irseq = cursor.irseq;
        kvlangFrameCtx_t *ctx = fctx[depth];
        if (ctx->epoch != addr_epoch)
            kvlangFrameCtxSync(ctx, addr_epoch);

        char err[256];
        err[0] = 0;
        if ((size_t)irseq < ctx->code->rows_cap &&
            (size_t)irseq < ctx->binds_cap &&
            (row = ctx->code->rows[irseq]) != NULL &&
            ctx->binds[irseq].bound &&
            ctx->binds[irseq].reenter_gen == ctx->reenter_gen) {
            bind = &ctx->binds[irseq];
        } else {
            row = NULL;
            bind = kvlangFrameRow(kv, ctx, irseq, &row, err, sizeof err);
            tpl_bind = NULL;
        }
        if (!bind || !row->opcode || !row->opcode[0]) {
            if (err[0])
                rc = execute_error(kv, vtid, cur, "decode: %.247s", err);
            else
                rc = execute_error(kv, vtid, cur,
                                   "RuntimeError: no instruction at %s", cur);
            break;
        }

#ifdef KV_COUNT
        if (row->result_kind)
            kvCSpec++;
        else if (row->opcode_id >= 0)
            kvCGen++;
#endif
        if (fast_on && bind->fk_state != 1 && cursor.prefix_ok) {
            int fi = irseq;
            int ns = kvlangFastRun(ctx, &fi, &pc_off, &status_off,
                                   cursor.prefix, cursor.prefix_len,
                                   fb_b[fb_i ^ 1], sizeof fb_b[0]);
            if (ns > 0) {
                cursor.irseq = fi;
                fb_i ^= 1;
                have_fb = true;
                continue;
            }
        }
        int exec_err = 0;
        int nloaded = row->nr;
        if (bind != tpl_bind || row != tpl_row) {
            row_template(&inst, reads, writes, write_offs, row, bind);
            tpl_bind = bind;
            tpl_row = row;
        }
        for (int i = 0; i < row->nr; i++) {
            kvlangBoundCell_t *c = &bind->cell[i];
            if (c->literal) {
                reads[i].value = *c->literal;
                continue;
            }
            int lr = operand_load(kv, c, row->view_pack, &reads[i].value);
            if (lr != 0) {
                exec_err =
                    lr == -2
                        ? execute_error(kv, vtid, cur,
                                        "TypeError: cannot read %s as %s",
                                        kvlangXvalueKind(&reads[i].value),
                                        c->type)
                        : execute_error(kv, vtid, cur,
                                        "RuntimeError: cannot read operand %d", i);
                nloaded = i;
                break;
            }
            if (c->pin)
                kvlangXvalueCopy(&reads[i].value);
        }
        for (int j = 0; exec_err == 0 && j < row->nw; j++) {
            if (row->load_write_value) {
                int lr = operand_load(kv, &bind->cell[row->nr + j], 0,
                                      &writes[j].value);
                if (lr != 0) {
                    exec_err =
                        lr == -2
                            ? execute_error(
                                  kv, vtid, cur,
                                  "TypeError: cannot read %s as %s",
                                  kvlangXvalueKind(&writes[j].value),
                                  bind->cell[row->nr + j].type)
                            : execute_error(
                                  kv, vtid, cur,
                                  "RuntimeError: cannot read write slot %d", j);
                    break;
                }
            } else {
                kvlangXvalueZero(&writes[j].value);
            }
        }
        uint64_t dyn_pin_mask[2] = {0, 0};
        if (__builtin_expect(bind->dyn_wmask != 0, 0) && exec_err == 0) {
            char derr[320];
            if (kvlangRowBindDynWrites(kv, cur_frame, row, bind, reads, writes,
                                       write_offs, dyn_pin_mask, derr,
                                       sizeof derr) != 0)
                exec_err = execute_error(kv, vtid, cur, "%s", derr);
        }
        if (exec_err != 0) {
            pinned_free(bind, nloaded, reads, dyn_pin_mask);
            rc = -1;
            break;
        }

        KV_LOG_DEBUG("[%s] PC=%s OP=%s R=%d W=%d", vtid, cur,
                       inst.opcode ? inst.opcode : "(empty)", inst.read_count,
                       inst.write_count);

        char *yield = NULL;
        f.pc = cur;
        f.frame_root = cur_frame;
        f.pc_out = fb_b[fb_i ^ 1];
        f.status_known = status;
        f.row = row;
        f.bind = bind;
        f.yield_pc = &yield;
        f.persist_failed = false;
        f.pc_feedback = false;
        cursor.dirty = true;
        exec_err = caps[row->handler_id].fn(&f);
        if (f.persist_failed)
            exec_err = -1;
        if (cursor.jump)
            cursor.jump = false;
        else if (cursor.dirty)
            cursor_ok = false;
        else
            cursor.irseq++;
        bool pc_fb = f.pc_feedback;
        if (exec_err == 0 && yield) {
            kvlangParkedFramesCleanupAbove(kv, vtid, depth);
            pinned_free(bind, row->nr, reads, dyn_pin_mask);
            free(reads);
            free(writes);
            fctx_pool_free(fpool);
            kvlangFuncCacheFree(&fcache);
            COUNT_REPORT();
            return execute_yield(out_pc, yield);
        }

        if (pc_fb) {
            fb_i ^= 1;
            have_fb = true;
        }
        pinned_free(bind, row->nr, reads, dyn_pin_mask);
        if (exec_err != 0) {
            rc = -1;
            break;
        }
    }

    kvlangParkedFramesCleanupAbove(kv, vtid, last_depth > 0 ? last_depth : 1);
    fctx_pool_free(fpool);
    kvlangFuncCacheFree(&fcache);
    COUNT_REPORT();
    free(reads);
    free(writes);
    return rc;
}

int kvlangKvcpuExecute(kvspace_t *kv, const char *pc) {
    int rc = kvlangKvcpuExecuteMode(kv, pc, KVMODE_WATCH, NULL);
    return rc == 1 ? 0 : rc;
}
