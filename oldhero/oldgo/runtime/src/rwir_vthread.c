#include "rwir_internal.h"
#include "func_code.h"
#include "xvaluebodyview.h"
#include <time.h>

int kvlangBuiltinVthreadCreate(kvlangFrame_t *f) {
    kvlangXvalue_t in[1]; int n = kvlangBuiltinReadInputs(f, in, 1);
    if (n < 1 || !kvlangXvalueIsCharKind(kvlangXvalueKind(&in[0]))) {
        kvlangBuiltinFreeInputs(in, n);
        return kvlangBuiltinSetError(f, "TypeError: vthread.create requires 1 string arg");
    }
    char *fn = kvlangXvalueValueString(&in[0]);
    char *vid = kvlangVthreadSpawn(f->kvspace, fn, NULL, 0);
    free(fn); kvlangBuiltinFreeInputs(in, n);
    if (!vid) return kvlangBuiltinSetError(f, "RuntimeError: vthread.create failed");
    kvlangXvalue_t r; kvlangXvalueNewCharUtf8(&r, vid);
    free(vid);
    int rc = kvlangBuiltinEmitResult(f, &r);
    return rc;
}

int kvlangBuiltinVthreadRun(kvlangFrame_t *f) {
    kvlangXvalue_t in[1]; int n = kvlangBuiltinReadInputs(f, in, 1);
    if (n < 1 || !kvlangXvalueIsCharKind(kvlangXvalueKind(&in[0]))) {
        kvlangBuiltinFreeInputs(in, n);
        return kvlangBuiltinSetError(f, "TypeError: vthread.run requires 1 string (vid) arg");
    }
    char *vid = kvlangXvalueValueString(&in[0]);
    kvlangBuiltinFreeInputs(in, n);
    char *subpc = NULL, *status = NULL;
    kvlangVthreadGet(f->kvspace, vid, &subpc, &status);
    free(status);
    if (!subpc || !subpc[0]) { free(subpc); kvlangBuiltinNextPc(f); return 0; }
    char *subout = NULL;
    int rc = kvlangKvcpuExecuteMode(f->kvspace, subpc, KVMODE_RETURN, &subout);
    free(subpc);
    if (rc < 0) {
        char *sp = NULL, *st = NULL;
        kvlangVthreadGet(f->kvspace, vid, &sp, &st);
        free(sp);
        int child_failed = st && strcmp(st, "error") == 0;
        free(st); free(vid); free(subout);
        if (child_failed) { kvlangBuiltinNextPc(f); return 0; }
        return kvlangBuiltinSetError(f, "RuntimeError: vthread.run failed");
    }
    free(vid);
    if (rc == 1) { *f->yield_pc = subout; return 0; }
    kvlangBuiltinNextPc(f);
    return 0;
}

int kvlangBuiltinVthreadCall(kvlangFrame_t *f) {
    kvlangXvalue_t in[1]; int n = kvlangBuiltinReadInputs(f, in, 1);
    if (n < 1 || !kvlangXvalueIsCharKind(kvlangXvalueKind(&in[0]))) {
        kvlangBuiltinFreeInputs(in, n);
        return kvlangBuiltinSetError(f, "TypeError: vthread.call requires 1 string arg");
    }
    char *fn = kvlangXvalueValueString(&in[0]);
    int rc = kvlangKvcpuDynamicCall(f, fn);
    free(fn); kvlangBuiltinFreeInputs(in, n);
    return rc;
}

int kvlangBuiltinVthreadSleep(kvlangFrame_t *f) {
    kvlangXvalue_t in[1]; int n = kvlangBuiltinReadInputs(f, in, 1);
    if (n < 1) { kvlangBuiltinFreeInputs(in, n); return kvlangBuiltinSetError(f, "TypeError: vthread.sleep requires 1 duration arg"); }
    int64_t ns = kvlangScalarI64(kvlangXvalueScalar(&in[0]));
    kvlangBuiltinFreeInputs(in, n);
    if (ns > 0) {
        struct timespec ts = { .tv_sec = ns / 1000000000LL, .tv_nsec = ns % 1000000000LL };
        kvlangBodyInvalidateAll();
        (void)kvspaceViewQuiesce(f->kvspace->handle, 1);
        nanosleep(&ts, NULL);
        (void)kvspaceViewQuiesce(f->kvspace->handle, 0);
        kvlangViewAckNow(f->kvspace);
    }
    kvlangBuiltinNextPc(f); return 0;
}

static int set_status(kvlangFrame_t *f, const char *status) {
    char npc[KV_KEY_MAX];
    if (kvlangRwirNextPcBuffer(f->pc, npc, sizeof npc) == 0)
        kvlangDie("next pc exceeds %zu bytes", sizeof npc);
    kvlangVthreadNextPc(f, npc, status);
    return 0;
}

int kvlangBuiltinVthreadSetStatus(kvlangFrame_t *f) {
    kvlangXvalue_t in[1]; int n = kvlangBuiltinReadInputs(f, in, 1);
    if (n < 1 || !kvlangXvalueIsCharKind(kvlangXvalueKind(&in[0]))) {
        kvlangBuiltinFreeInputs(in, n);
        return kvlangBuiltinSetError(f, "TypeError: vthread.setstatus requires 1 string arg");
    }
    char *status = kvlangXvalueValueString(&in[0]);
    int rc = set_status(f, status);
    free(status); kvlangBuiltinFreeInputs(in, n);
    return rc;
}

int kvlangBuiltinDebugger(kvlangFrame_t *f) {
    return set_status(f, "paused");
}
