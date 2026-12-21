#include "runtime_internal.h"
#include "rwir_internal.h"

__attribute__((visibility("hidden"))) int
kvlangXvalueCoerce(const char *type, const kvlangXvalue_t *v, uint8_t *buf,
                   size_t cap, kvlangXvalue_t *out) {
    *out = *v;
    if (!type || !type[0] || strchr(type, '|'))
        return 0;
    int tid = kvlangLangtypeId(type, strlen(type));
    kvlangLangtype vkx;
    memset(&vkx, 0, sizeof vkx);
    int sk = KVLANG_LT_NONE;
    if (v->bytes && v->length) {
        kvlangLangtypeParse(xh_langtype_of(v),
                            (int32_t)xh_langtype_len_of(v), &vkx);
        sk = kvlangXvalueScalar(v).kind_id;
    }
    if ((kvlangLangtypeIsNum(tid) || tid == KVLANG_LT_BOOL) && vkx.ndim != 0)
        return -1;
    if (kvlangLangtypeIsInt(tid) || kvlangLangtypeIsFloat(tid)) {
        if (sk == KVLANG_LT_NONE || !kvlangLangtypeIsNum(sk))
            return -1;
        if (sk == tid)
            return 0;
        return kvlangScalarCast(tid, kvlangXvalueScalar(v), buf, cap, out);
    }
    if (tid == KVLANG_LT_BOOL)
        return sk == KVLANG_LT_BOOL ? 0 : -1;
    if (kvlangLangtypeIsChar(tid))
        return sk == tid ? 0 : -1;
    if (tid == KVLANG_LT_TIME || tid == KVLANG_LT_DURATION)
        return sk == tid ? 0 : -1;
    if (type[0] == '*') {
        if (sk == KVLANG_LT_NONE || !v->bytes)
            return 0;
        return xh_is_ptr(v->bytes) ? 0 : -1;
    }
    return 0;
}

__attribute__((visibility("hidden"))) int
kvlangCoerceAssign(kvlangFrame_t *f, const char *type, const kvlangXvalue_t *v,
                   uint8_t *buf, size_t cap, kvlangXvalue_t *out) {
    if (kvlangXvalueCoerce(type, v, buf, cap, out) == 0)
        return 0;
    if (kvlangXvalueNone(v) && kvlangTypeIsNumScalar(type))
        return kvlangBuiltinSetError(f, "TypeError: cannot write None to %s slot",
                                     type);
    return kvlangBuiltinSetError(f, "TypeError: cannot assign %s to %s at %s",
                                 kvlangXvalueKind(v), type, f->pc);
}

__attribute__((visibility("hidden"))) int
kvlangCoerceAll(kvlangFrame_t *f, const char *type, const kvlangXvalue_t *in,
                int n, uint8_t (*bufs)[64], kvlangXvalue_t *out) {
    for (int i = 0; i < n; i++) {
        uint8_t tmp[64];
        uint8_t *dst = bufs ? bufs[i] : tmp;
        if (kvlangCoerceAssign(f, type, &in[i], dst, 64, &out[i]) != 0)
            return -1;
    }
    return 0;
}
