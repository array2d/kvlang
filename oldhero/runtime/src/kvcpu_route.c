#include "runtime_internal.h"
#include "func_code.h"
#include "kvcpu_internal.h"


int kvlangHandoffExternalRwir(kvspace_t *kv, const char *vtid, const char *pc,
                          kvlangRwirInst_t *inst) {
    char *base = kvlangKeytreeRwir(inst->opcode);
    char vids[KV_KEY_MAX];
    kvlangKeyFormat(vids, sizeof vids, "%s/vids/%s", base, vtid);
    kvlangXvalue_t pv;
    kvlangXvalueNewCharUtf8(&pv, pc);
    kvlangKvPair_t p = {vids, pv};
    char err[256];
    int set_rc = kvlangKvspaceSet(kv, &p, 1, err, sizeof err);
    kvlangXvalueFree(&pv);
    if (set_rc != 0) {
        free(base);
        return -1;
    }

    kvlangXvalue_t none;
    kvlangXvalueZero(&none);
    kvlangXvalue_t got;
    kvlangXvalueZero(&got);
    int rc = kvlangKvspaceWatch(kv, vids, &none, 30000000000ULL, &got);
    free(base);
    if (rc != 0) {
        char msg[256];
        snprintf(msg, sizeof msg,
                 "RuntimeError: external rwir %s handoff failed", inst->opcode);
        kvlangVthreadSetError(kv, vtid, pc, msg);
        return -1;
    }
    return 0;
}


bool kvlangNotInMyRwirCaps(kvspace_t *k, const char *opcode) {
    if (opcode[0] == '/')
        return false;
    char *key = kvlangKeytreeRwir(opcode);
    kvlangXvalue_t v;
    kvlangXvalueZero(&v);
    kvlangKvspaceGetOne(k, key, &v);
    bool yes =
        !kvlangXvalueNone(&v) && kvlangXvalueKindIs(&v, KVSPACE_KIND_DEF_RWIR);
    free(key);
    return yes;
}

int kvlangRwirextHandoff(void *kvspace, const char *vtid, const char *pc) {
    kvspace_t k = {kvspace};
    char *fr = kvlangKeytreeFrameRoot(pc);
    if (!fr)
        return -1;
    char *lb = kvlangKeytreeStack(fr);
    kvlangRwirInst_t inst;
    char err[256];
    if (kvlangRwirDecode(&k, lb, pc, &inst, err, sizeof err) != 0) {
        free(fr);
        free(lb);
        return -1;
    }
    free(lb);
    int rc = kvlangHandoffExternalRwir(&k, vtid, pc, &inst);
    free(fr);
    kvlangRwirInstructionFree(&inst);
    return rc;
}

__attribute__((visibility("hidden"))) int kvlangKvcpuRoute(kvlangFrame_t *f) {
    kvspace_t *kv = f->kvspace;
    const char *vtid = f->vthread_id;
    const char *cur = f->pc;
    kvlangRwirInst_t *inst = f->instruction;
    const kvlangCodeRow_t *row = f->row;
    if (kvlangDispatchIsDelegatedOp(kv, inst->opcode)) {
        int rc = kvlangDispatchDelegate(kv, vtid, cur, inst);
        if (rc == KVLANG_DELEGATE_LOCAL)
            goto user_call;
        *f->addr_epoch += 1;
        return rc;
    }
    if (row->is_def_rwir) {
        int rc = 0;
        if (row->def_read_sig)
            rc = check_read_types(kv, vtid, cur, inst->opcode,
                                  row->def_read_sig, row->def_read_count,
                                  row->def_dynamic, inst->reads,
                                  inst->read_count);
        if (rc == 0 && row->def_write_sig)
            rc = check_write_types(kv, vtid, cur, inst->opcode,
                                   row->def_write_sig, row->def_write_count);
        if (rc == 0 && f->mode == KVMODE_RETURN) {
            *f->yield_pc = f->out_pc ? strdup(cur) : strdup("");
            return 0;
        }
        if (rc == 0)
            rc = kvlangHandoffExternalRwir(kv, vtid, cur, inst);
        *f->addr_epoch += 1;
        return rc;
    }
user_call:
    return kvlangKvcpuCallOpcode(kv, vtid, cur, f->status_known, inst->opcode,
                                 inst->reads, inst->read_count, inst->writes,
                                 inst->write_count, f->pc_out, f->pc_out_cap,
                                 &f->pc_feedback, f->pc_off, f->status_off,
                                 f->pc_view_state, f->cursor);
}
