#pragma once
#include "const.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint16_t headlen;
    uint8_t ref;
    uint8_t storetype;
    int32_t body_len;
    int32_t ndim;
    int32_t dims[8];
    uint8_t langtype[256];
    int32_t langtype_len;
    int32_t body_offset;
    uint64_t body_cap;
} kvspaceHead_t;

#define KVSPACE_REF_INLINE 0
#define KVSPACE_REF_PTR 1
#define KVSPACE_REF_EXT 2
#define KVSPACE_STORETYPE_FIXED_SMALL 0
#define KVSPACE_STORETYPE_SLACK 1

extern void *kvspaceConnect(const char *dsn);
extern void kvspaceClose(void *h);
extern int kvspaceGet(void *h, const char *key, int resolve, uint8_t **out,
                      uint32_t *out_len);
extern int kvspaceSetValue(void *h, const char *key, const uint8_t *value,
                           uint32_t value_len, char *err, uint32_t err_cap);

typedef struct {
    uint32_t block_id;
    uint32_t gen;
    uint32_t parent_id;
    uint32_t depth;
} kvspaceRef_t;

typedef struct {
    uint8_t *head; uint8_t *body; uint32_t headlen; uint32_t value_len;
    uint64_t cap; uint64_t body_cap;
    uint32_t struct_gen; uint32_t value_gen;
    uint64_t store_id; uint32_t node_id; uint32_t _pad;
} kvspaceViewToken_t;
extern int kvspaceViewResolve(void *h, const char *key, kvspaceViewToken_t *tok);
extern int kvspaceViewFromRef(void *h, const kvspaceRef_t *ref,
                              const char *key_fallback, kvspaceViewToken_t *tok);
extern int kvspaceViewResolveFrom(void *h, const kvspaceRef_t *parent,
                                  const char *rel, kvspaceViewToken_t *tok);
extern int kvspaceViewCheck(void *h, const kvspaceViewToken_t *tok);
extern int kvspaceViewRefresh(void *h, kvspaceViewToken_t *tok, const char *key);
extern int kvspaceViewAck(void *h, uint32_t *epoch);
extern int kvspaceViewQuiesce(void *h, int on);

typedef struct {
    uint8_t *head;
    uint32_t headlen;
    uint8_t *body;
    uint64_t body_cap;
    uint64_t cap;
} kvspaceXvalueBodyView_t;
extern int kvspaceXvalueBodyView(void *h, const kvspaceRef_t *ref,
                           const char *key_fallback, kvspaceXvalueBodyView_t *out);

extern int kvspaceResolveRef(void *h, const char *key, kvspaceRef_t *ref);
extern int kvspaceGetByRef(void *h, kvspaceRef_t *ref, const char *key_fallback,
                           uint8_t **out, uint32_t *out_len);
extern int kvspaceSetPartByRef(void *h, kvspaceRef_t *ref,
                               const char *key_fallback, uint32_t offset,
                               const uint8_t *buf, uint32_t buf_len, char *err,
                               uint32_t err_cap);
extern int kvspaceSetValueByRef(void *h, kvspaceRef_t *ref,
                                const char *key_fallback,
                                const uint8_t *value, uint32_t value_len,
                                char *err, uint32_t err_cap);

extern int kvspaceWriteNewPlace(void *h, const char *key, uint8_t ref,
                                uint8_t storetype, uint32_t body_len,
                                uint64_t body_cap, const char *langtype,
                                uint8_t **body, char *err, uint32_t err_cap);

extern int kvspaceGetPart(void *h, const char *key, uint32_t offset,
                          uint32_t len, uint8_t **out, uint32_t *out_len);
extern int kvspaceSetPart(void *h, const char *key, uint32_t offset,
                          const uint8_t *buf, uint32_t buf_len, char *err,
                          uint32_t err_cap);
extern int kvspaceGetHead(void *h, const char *key, kvspaceHead_t *out);
extern int kvspaceListLen(void *h, const char *prefix, int expand_ext,
                          int resolve, int32_t *out_count);
extern int kvspaceListAt(void *h, const char *prefix, int expand_ext,
                         int resolve, int32_t idx, uint8_t *buf,
                         uint32_t buf_cap, uint32_t *out_len);
extern int kvspaceDel(void *h, const char *const *keys, uint32_t nkeys,
                      char *err, uint32_t err_cap);
extern int kvspaceDelTree(void *h, const char *prefix, char *err,
                          uint32_t err_cap);
extern int kvspaceCp(void *h, const char *src, const char *dst, char *err,
                     uint32_t err_cap);
extern int kvspaceCpTree(void *h, const char *src, const char *dst, char *err,
                         uint32_t err_cap);
extern int kvspaceCpList(void *h, const char *src, const char *dst, char *err,
                         uint32_t err_cap);
extern int kvspaceMkindex(void *h, const char *path, uint32_t capacity,
                          char *err, uint32_t err_cap);
extern int kvspaceMkindexExt(void *h, const char *path, const char *ext_path,
                             char *err, uint32_t err_cap);
extern int kvspaceRmindexExt(void *h, const char *path, char *err,
                             uint32_t err_cap);
extern int kvspaceWatch(void *h, const char *key, const uint8_t *target,
                        uint32_t target_len, uint64_t tick_ns, uint8_t **out,
                        uint32_t *out_len);
#define KVSPACE_XVALUE_HEAD_LEN 8u
#define KVSPACE_XVALUE_ST_SHORT 0u
#define KVSPACE_XVALUE_ST_SLACK 1u
#define KVSPACE_XVALUE_ST_LARGE 2u
#define KVSPACE_XVALUE_ST_EXT   3u
#define KVSPACE_XVALUE_PTR_INLINE 0u
#define KVSPACE_XVALUE_PTR_PTR    1u
#define KVSPACE_XVALUE_PTR_EXT    2u
#define UINT48_MAX UINT64_C(0xFFFFFFFFFFFF)
typedef struct {
    uint8_t len[6];
    uint8_t storetype;
    uint8_t ptr;
} kvspaceXvalueHead;
static inline uint64_t kvspaceXvalueHeadLen(const kvspaceXvalueHead *h) {
    uint64_t v = 0;
    for (int i = 5; i >= 0; i--)
        v = (v << 8) | h->len[i];
    return v;
}
static inline void kvspaceXvalueHeadSetLen(kvspaceXvalueHead *h, uint64_t v) {
    for (int i = 0; i < 6; i++) {
        h->len[i] = (uint8_t)(v & 0xff);
        v >>= 8;
    }
}
extern int kvspaceXvalueHeadNewNone(uint8_t **out, uint64_t *out_len);
extern int kvspaceXvalueHeadNewScalar(uint8_t storetype, const uint8_t *raw,
                                      uint32_t raw_len, const char *langtype,
                                      uint8_t **out, uint64_t *out_len);
extern int kvspaceXvalueHeadNewSlack(const uint8_t *data, uint64_t data_len,
                                     uint64_t cap, const char *langtype,
                                     uint8_t **out, uint64_t *out_len);
extern int kvspaceXvalueHeadNewTensor(const uint64_t *dims, uint32_t ndim,
                                      const uint8_t *raw, uint64_t raw_len,
                                      const char *langtype,
                                      uint8_t **out, uint64_t *out_len);
extern int kvspaceXvalueHeadNewCode(const uint8_t *body, uint64_t body_len,
                                    uint64_t cap, const char *langtype,
                                    uint8_t **out, uint64_t *out_len);
extern int kvspaceNewPtr(const char *target_langtype, const char *target,
                         uint8_t **out, uint32_t *out_len);
extern int kvspaceNewChar(const uint8_t *bytes, uint32_t len,
                          const char *langtype, uint8_t **out,
                          uint32_t *out_len);
extern int kvspaceNewBool(uint8_t v, const char *langtype, uint8_t **out,
                          uint32_t *out_len);
extern int kvspaceNewInt64(int64_t v, const char *langtype, uint8_t **out,
                           uint32_t *out_len);

extern int kvspaceNewFloat64(double v, const char *langtype, uint8_t **out,
                             uint32_t *out_len);


#define MAX_PARAMS 128
#define MAX_STACK_DEPTH 256
#define X_MAX_NDIM 8


typedef struct {
    const char *kind;
    int32_t kind_len;
    int32_t ndim;
    int32_t dims[X_MAX_NDIM];
    int32_t array_len;
} kvlangLangtype;

void kvlangLangtypeParse(const uint8_t *langtype, int32_t langtype_len,
                         kvlangLangtype *out);


typedef struct {
    uint8_t *bytes;
    uint32_t length;
    char langtype[256];
    uint32_t langtype_len;
} kvlangXvalue_t;

typedef struct {
    char *key;
    kvlangXvalue_t value;
} kvlangKvPair_t;

typedef struct {
    void *handle;
    bool shm;
    bool xvaluebodyview_unsupported;
    int8_t slot_view_sup;
} kvspace_t;


#define KV_KEY_MAX 1024

void kvlangDie(const char *fmt, ...)
    __attribute__((noreturn, format(printf, 1, 2)));
size_t kvlangKeyFormat(char *buf, size_t cap, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
char *kvlangStringFormat(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));
char *kvlangStringCopyN(const char *s, size_t n);


#define KVSPACE_XVALUE_ATTR_TAG_LANGTYPE 1u

static inline uint32_t xh_attr_write(uint8_t *dst, const char *langtype) {
    uint32_t ltl = langtype ? (uint32_t)strlen(langtype) : 0;
    uint32_t alen = 2 + (ltl ? 3 + ltl : 0);
    dst[0] = (uint8_t)alen;
    dst[1] = (uint8_t)(alen >> 8);
    if (ltl) {
        dst[2] = KVSPACE_XVALUE_ATTR_TAG_LANGTYPE;
        dst[3] = (uint8_t)ltl;
        dst[4] = (uint8_t)(ltl >> 8);
        memcpy(dst + 5, langtype, ltl);
    }
    return alen;
}

static inline uint64_t xh_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static inline uint64_t xh_rd64(const uint8_t *p) {
    return (uint64_t)xh_rd32(p) | ((uint64_t)xh_rd32(p + 4) << 32);
}

static inline uint64_t xh_len(const uint8_t *d) {
    return kvspaceXvalueHeadLen((const kvspaceXvalueHead *)d);
}
static inline const uint8_t *xh_body(const uint8_t *d) {
    return d + KVSPACE_XVALUE_HEAD_LEN;
}
static inline uint8_t xh_storetype(const uint8_t *d) { return d[6]; }
static inline uint8_t xh_ptr(const uint8_t *d) { return d[7]; }
static inline bool xh_is_ptr(const uint8_t *d) {
    return d[7] == KVSPACE_XVALUE_PTR_PTR;
}
static inline bool xh_is_ext(const uint8_t *d) {
    return d[7] == KVSPACE_XVALUE_PTR_EXT;
}
static inline bool xh_is_none(const uint8_t *d) {
    return d[7] != KVSPACE_XVALUE_PTR_PTR &&
           d[7] != KVSPACE_XVALUE_PTR_EXT && xh_len(d) == 0;
}
static inline int32_t xh_content_len(const uint8_t *d) {
    uint64_t n = xh_len(d);
    return n > INT32_MAX ? -1 : (int32_t)n;
}
static inline uint32_t xh_body_len(const uint8_t *d) {
    uint64_t n = xh_len(d);
    return n > UINT32_MAX ? 0 : (uint32_t)n;
}


static inline bool kvlangXvalueNone(const kvlangXvalue_t *v) {
    if (!v->bytes || v->length < KVSPACE_XVALUE_HEAD_LEN)
        return true;
    if (!xh_is_none(v->bytes))
        return false;
    uint32_t n = v->langtype_len;
    return n == 0 || v->langtype[0] == '*' ||
           (n == 4 && memcmp(v->langtype, "None", 4) == 0);
}
static inline void kvlangXvalueZero(kvlangXvalue_t *v) {
    v->bytes = NULL;
    v->length = 0;
    v->langtype[0] = 0;
    v->langtype_len = 0;
}

static inline const char *kvlangRwirDynMember(const char *desc) {
    const char *dot = desc ? strstr(desc, MEMBER_SEP) : NULL;
    return dot && dot != desc && dot[MEMBER_SEP_LEN] == '*' ? dot : NULL;
}

#define KVLANG_KEYTEXT_OVERFLOW ((size_t)-1)
#define KVLANG_KEYTEXT_TYPE ((size_t)-2)
__attribute__((visibility("hidden"))) size_t
kvlangMemberKeyText(const kvlangXvalue_t *v, char *buf, size_t cap, char *err,
                    size_t errsz);
__attribute__((visibility("hidden"))) char *
kvlangMemberKeyTextDup(const kvlangXvalue_t *v, char *err, size_t errsz);
__attribute__((visibility("hidden"))) const char *kvlangRwirDynKeyError(void);

static inline const char *xh_langtype_of(const kvlangXvalue_t *v) {
    return kvlangXvalueNone(v) ? "" : v->langtype;
}
static inline uint32_t xh_langtype_len_of(const kvlangXvalue_t *v) {
    return kvlangXvalueNone(v) ? 0u : v->langtype_len;
}
static inline uint32_t xh_langtype_copy_of(const kvlangXvalue_t *v, char *buf,
                                           size_t cap) {
    if (cap == 0)
        return 0;
    uint32_t n = xh_langtype_len_of(v);
    if (n > cap - 1)
        n = (uint32_t)(cap - 1);
    memcpy(buf, xh_langtype_of(v), n);
    buf[n] = 0;
    return n;
}
char *kvlangXvalueLangtypeDup(const kvlangXvalue_t *v);
void kvlangXvalueFree(kvlangXvalue_t *v);
void kvlangXvalueCopy(kvlangXvalue_t *v);
__attribute__((visibility("hidden"))) uint32_t
kvlangSlackCharToWire(const uint8_t *raw, uint32_t len, uint32_t cap,
                      uint8_t *buf, uint32_t bufsize);

uint32_t kvlangScalarToWire(const char *kind, const uint8_t *raw, uint32_t len,
                            uint8_t *buf, uint32_t cap);
void kvlangXvalueSetBytes(kvlangXvalue_t *v, uint8_t *data,
                          uint32_t len);
int kvlangXvalueHead(const kvlangXvalue_t *v,
                     kvspaceHead_t *h);
const char *kvlangXvalueKind(const kvlangXvalue_t *v);
bool kvlangXvalueKindIs(const kvlangXvalue_t *v, const char *kind);
int kvlangXvalueLangtype(const kvlangXvalue_t *v, char *buf,
                         size_t cap);
bool kvlangKindIsMap(
    const char *kind);
__attribute__((visibility("hidden"))) void kvlangPcCacheInvalidate(void);
bool kvlangXvalueIsPtr(const kvlangXvalue_t *v);
int32_t kvlangXvalueArrayLen(const kvlangXvalue_t *v);
const uint8_t *kvlangXvalueBody(const kvlangXvalue_t *v, const kvspaceHead_t *h,
                                int32_t *out_len);
char *kvlangXvaluePtrTarget(const kvlangXvalue_t *v);
char *kvlangXvalueValueString(
    const kvlangXvalue_t *v);
char *kvlangXvalueSlotName(const kvlangXvalue_t *v);
bool kvlangXvalueIsCharKind(const char *kind);
bool kvlangXvalueIsIntKind(const char *kind);
bool kvlangXvalueIsUintKind(const char *kind);
bool kvlangXvalueIsFloatKind(const char *kind);
bool kvlangXvalueIsNumKind(const char *kind);

enum {
    KVLANG_LT_UNKNOWN = 0,
    KVLANG_LT_NONE,
    KVLANG_LT_BOOL,
    KVLANG_LT_INT8,
    KVLANG_LT_INT16,
    KVLANG_LT_INT32,
    KVLANG_LT_INT64,
    KVLANG_LT_UINT8,
    KVLANG_LT_UINT16,
    KVLANG_LT_UINT32,
    KVLANG_LT_UINT64,
    KVLANG_LT_FLOAT32,
    KVLANG_LT_FLOAT64,
    KVLANG_LT_CHAR_UTF32,
    KVLANG_LT_CHAR_UTF8,
    KVLANG_LT_CHAR_ASCII,
    KVLANG_LT_MAP,
    KVLANG_LT_RWIR,
    KVLANG_LT_RWFUNC,
    KVLANG_LT_SCOPE,
    KVLANG_LT_STRUCT,
    KVLANG_LT_TIME,
    KVLANG_LT_DURATION,
    KVLANG_LT_COUNT
};
int kvlangLangtypeId(const char *s, size_t len);
const char *kvlangLangtypeKind(int id);
int kvlangXvalueLangtypeId(const kvlangXvalue_t *v);
static inline bool kvlangLangtypeIsSint(int id) {
    return id >= KVLANG_LT_INT8 && id <= KVLANG_LT_INT64;
}
static inline bool kvlangLangtypeIsUint(int id) {
    return id >= KVLANG_LT_UINT8 && id <= KVLANG_LT_UINT64;
}
static inline bool kvlangLangtypeIsInt(int id) {
    return id >= KVLANG_LT_INT8 && id <= KVLANG_LT_UINT64;
}
static inline bool kvlangLangtypeIsFloat(int id) {
    return id == KVLANG_LT_FLOAT32 || id == KVLANG_LT_FLOAT64;
}
static inline bool kvlangLangtypeIsNum(int id) {
    return id >= KVLANG_LT_INT8 && id <= KVLANG_LT_FLOAT64;
}
static inline bool kvlangLangtypeIsChar(int id) {
    return id >= KVLANG_LT_CHAR_UTF32 && id <= KVLANG_LT_CHAR_ASCII;
}
static inline bool kvlangTypeIsNumScalar(const char *type) {
    return type && type[0] &&
           kvlangLangtypeIsNum(kvlangLangtypeId(type, strlen(type)));
}
static inline int kvlangLangtypeIntWidth(int id) {
    if (id >= KVLANG_LT_INT8 && id <= KVLANG_LT_INT64)
        return 8 << (id - KVLANG_LT_INT8);
    if (id >= KVLANG_LT_UINT8 && id <= KVLANG_LT_UINT64)
        return 8 << (id - KVLANG_LT_UINT8);
    return 0;
}
static inline int kvlangLangtypeElemSize(int id) {
    if (kvlangLangtypeIsInt(id))
        return kvlangLangtypeIntWidth(id) / 8;
    if (id == KVLANG_LT_FLOAT32)
        return 4;
    if (id == KVLANG_LT_FLOAT64)
        return 8;
    if (id == KVLANG_LT_BOOL)
        return 1;
    if (id == KVLANG_LT_CHAR_UTF32)
        return 4;
    if (id == KVLANG_LT_CHAR_UTF8 || id == KVLANG_LT_CHAR_ASCII)
        return 1;
    if (id == KVLANG_LT_TIME || id == KVLANG_LT_DURATION)
        return 8;
    return 0;
}

bool kvlangLangtypeValid(const char *expr);
bool kvlangLangtypeMatch(const char *expr, const char *kind, int32_t ndim,
                         const int32_t *dims);
typedef struct {
    int kind_id;
    const uint8_t *bytes;
    int32_t length;
} kvlangScalar_t;
kvlangScalar_t kvlangXvalueScalar(const kvlangXvalue_t *v);
__attribute__((visibility("hidden"))) int
kvlangScalarCast(int target_id, kvlangScalar_t s, uint8_t *buf, size_t cap,
                 kvlangXvalue_t *out);

__attribute__((visibility("hidden"))) int
kvlangXvalueCoerce(const char *type, const kvlangXvalue_t *v, uint8_t *buf,
                   size_t cap, kvlangXvalue_t *out);

static inline const char *kvlangDeclElemKind(const char *ty, char *buf,
                                             size_t cap) {
    if (!ty || !ty[0] || strchr(ty, '|') || !strchr(ty, '['))
        return NULL;
    const char *p = strstr(ty, MEMBER_SEP);
    if (p)
        p += MEMBER_SEP_LEN;
    else {
        p = strchr(ty, ']');
        if (!p)
            return NULL;
        p++;
    }
    if (!p[0] || p[0] == '[' || strchr(p, '[') || strlen(p) >= cap)
        return NULL;
    snprintf(buf, cap, "%s", p);
    return buf;
}
int64_t kvlangScalarReadInt64(int id, const uint8_t *body);
double kvlangScalarReadFloat64(int id, const uint8_t *body);
uint64_t kvlangScalarReadUint64(int id, const uint8_t *body);
static inline int64_t kvlangScalarI64(kvlangScalar_t s) {
    return kvlangScalarReadInt64(s.kind_id, s.bytes);
}
static inline double kvlangScalarF64(kvlangScalar_t s) {
    return kvlangScalarReadFloat64(s.kind_id, s.bytes);
}
static inline uint64_t kvlangScalarU64(kvlangScalar_t s) {
    return kvlangScalarReadUint64(s.kind_id, s.bytes);
}
uint32_t kvlangXvalueChar32At(const kvlangXvalue_t *v, int32_t idx);
int32_t kvlangXvalueElemSize(const char *kind);

static inline const uint8_t *xh_body_of(const kvlangXvalue_t *v) {
    return kvlangXvalueNone(v) ? NULL : xh_body(v->bytes);
}
static inline int32_t xh_content_len_of(const kvlangXvalue_t *v) {
    return kvlangXvalueNone(v) ? 0 : xh_content_len(v->bytes);
}

static inline void kvlangXvalueSetHeadLangtype(kvlangXvalue_t *v,
                                               const kvspaceHead_t *h) {
    int32_t n = h->langtype_len;
    if (n < 0)
        n = 0;
    if (n > 255)
        n = 255;
    if (n > 0)
        memcpy(v->langtype, h->langtype, (size_t)n);
    v->langtype[n] = 0;
    v->langtype_len = (uint32_t)n;
}

static inline void kvlangXvalueSetLangtype(kvlangXvalue_t *v, const char *kind,
                                           uint32_t len) {
    if (len > 255)
        len = 255;
    if (len > 0)
        memcpy(v->langtype, kind, len);
    v->langtype[len] = 0;
    v->langtype_len = len;
}

static inline void kvlangXvalueLangtypeFromWire(kvlangXvalue_t *v) {
    v->langtype[0] = 0;
    v->langtype_len = 0;
    const uint8_t *d = v->bytes;
    if (!d || v->length < KVSPACE_XVALUE_HEAD_LEN + 2u)
        return;
    uint64_t at = xh_len(d);
    if (at > (uint64_t)v->length - KVSPACE_XVALUE_HEAD_LEN - 2u)
        return;
    at += KVSPACE_XVALUE_HEAD_LEN;
    uint32_t alen = (uint32_t)d[at] | ((uint32_t)d[at + 1] << 8);
    if (alen < 2u || at + alen > v->length)
        return;
    uint64_t p = at + 2u, end = at + alen;
    while (p + 3u <= end) {
        uint32_t rl = (uint32_t)d[p + 1] | ((uint32_t)d[p + 2] << 8);
        if (p + 3u + rl > end)
            return;
        if (d[p] == KVSPACE_XVALUE_ATTR_TAG_LANGTYPE) {
            kvlangXvalueSetLangtype(v, (const char *)d + p + 3, rl);
            return;
        }
        p += 3u + rl;
    }
}
static inline void kvlangXvalueSetWire(kvlangXvalue_t *v, uint8_t *bytes,
                                       uint32_t len) {
    v->bytes = bytes;
    v->length = len;
    kvlangXvalueLangtypeFromWire(v);
}
static inline void kvlangXvalueBorrow(kvlangXvalue_t *dst,
                                      const kvlangXvalue_t *src) {
    dst->bytes = src->bytes;
    dst->length = src->length;
    kvlangXvalueSetLangtype(dst, src->langtype, src->langtype_len);
}
static inline bool kvlangXvalueScalarTyped(const kvlangXvalue_t *v, int kid,
                                           kvlangScalar_t *out) {
    if (!v->bytes || v->length < KVSPACE_XVALUE_HEAD_LEN)
        return false;
    out->kind_id = kid;
    out->bytes = xh_body(v->bytes);
    out->length = kvlangLangtypeElemSize(kid);
    return true;
}


void kvlangXvalueNewInt64(kvlangXvalue_t *v, int64_t n);
void kvlangXvalueNewFloat64(kvlangXvalue_t *v, double f);
void kvlangXvalueNewBool(kvlangXvalue_t *v, bool b);
void kvlangXvalueNewCharUtf8(kvlangXvalue_t *v, const char *s);
void kvlangXvalueNewCharUtf32(kvlangXvalue_t *v,
                              const char *s);
void kvlangXvalueNewCharKind(kvlangXvalue_t *v, const char *kind,
                             const char *s);
void kvlangXvalueNewPtr(kvlangXvalue_t *v, const char *target_langtype,
                        const char *target);
void kvlangXvalueNewDefRwir(kvlangXvalue_t *v, int32_t nr, int32_t nw,
                            int dynamic);
void kvlangXvalueNewDefLangtype(kvlangXvalue_t *v, const char *langtype);
void kvlangXvalueNew(kvlangXvalue_t *v, const char *kind, const uint8_t *raw,
                        uint32_t raw_len, int32_t al);
void kvlangXvalueNewDims(kvlangXvalue_t *v, const char *kind,
                            const uint8_t *raw, uint32_t raw_len,
                            const int32_t *dims, int32_t ndim);

void kvlangFormatFloat(char *out, size_t cap, double v);


kvspace_t *kvlangKvspaceConnect(const char *dsn);
void kvlangKvspaceDisconnect(kvspace_t *k);
int kvlangKvspaceGetOne(kvspace_t *k, const char *key,
                        kvlangXvalue_t *out);
int kvlangKvspaceGetMember(kvspace_t *k, const char *dir, const char *name,
                           kvlangXvalue_t *out);
int kvlangKvspaceGetPart(kvspace_t *k, const char *key, uint32_t off,
                         uint32_t len,
                         kvlangXvalue_t *out);
int kvlangKvspaceSetPart(kvspace_t *k, const char *key, uint32_t off,
                         const uint8_t *buf, uint32_t buf_len, char *err,
                         uint32_t err_cap);
int kvlangKvspaceGetHead(kvspace_t *k, const char *key,
                         kvspaceHead_t *out);
int kvlangKvspaceSet(kvspace_t *k, const kvlangKvPair_t *pairs, int n,
                     char *err, uint32_t err_cap);
int kvlangKvspaceSetChar(kvspace_t *k, const char *key, const char *s);
int kvlangKvspaceDelete(kvspace_t *k, const char *key, char *err,
                        uint32_t err_cap);
int kvlangKvspaceDeleteTree(kvspace_t *k, const char *prefix, char *err,
                            uint32_t err_cap);
int kvlangKvspaceCopy(kvspace_t *k, const char *src, const char *dst, char *err,
                      uint32_t err_cap);
int kvlangKvspaceCopyTree(kvspace_t *k, const char *src, const char *dst,
                          char *err, uint32_t err_cap);
int kvlangKvspaceCopyList(kvspace_t *k, const char *src, const char *dst,
                          char *err, uint32_t err_cap);
int kvlangKvspaceMakeIndex(kvspace_t *k, const char *path, uint32_t capacity,
                           char *err, uint32_t err_cap);
int kvlangKvspaceExtensionIndex(kvspace_t *k, const char *path, const char *ext,
                                char *err, uint32_t err_cap);
int kvlangKvspaceDeleteExtensionIndex(kvspace_t *k, const char *path, char *err,
                                      uint32_t err_cap);
int kvlangKvspaceListLen(kvspace_t *k, const char *prefix, bool expand_ext,
                         bool resolve, int *out_count);
int kvlangKvspaceListAt(kvspace_t *k, const char *prefix, bool expand_ext,
                        bool resolve, int idx, char **out_name);
int kvlangKvspaceList(kvspace_t *k, const char *prefix, bool expand_ext,
                      bool resolve, char ***out_names,
                      int *out_count);
int kvlangKvspaceWatch(kvspace_t *k, const char *key,
                       const kvlangXvalue_t *target, uint64_t tick_ns,
                       kvlangXvalue_t *out);


#define SEG_LIB RUNTIME_MEMBER_SEP "lib"
#define SEG_PC "pc"
#define SEG_STATUS "status"
#define SEG_CALLPC "callpc"
#define SEG_RETURNPC "returnpc"
#define SEG_RO "ro"
#define SEG_MSG "msg"
#define LIB_ROOT "/lib"
#define VTHREAD_ROOT "/vthread"

const char *kvlangKeytreeVthreadIdFromPc(const char *pc, char *out,
                                         size_t cap);
char *kvlangKeytreeStack(const char *root);
size_t kvlangKeytreeStackBuffer(const char *root, char *buf,
                                size_t cap);
char *kvlangKeytreeFrameRoot(const char *pc);
size_t kvlangKeytreeFrameRootBuffer(const char *pc, char *buf,
                                    size_t cap);
char *kvlangKeytreeEntryPc(const char *root);
char *kvlangKeytreeFrameAt(const char *vtid, int depth);
int kvlangKeytreeFrameNum(const char *path);
char *kvlangKeytreeIrseqPc(const char *frame_root, int irseq);
static inline size_t kvlangKeytreeIrseqPcBuffer(const char *frame_root,
                                                int irseq, char *buf,
                                                size_t cap) {
    if (!frame_root || !buf || irseq < 0)
        return 0;
    size_t n = strlen(frame_root);
    while (n > 0 && frame_root[n - 1] == '/')
        n--;
    char digits[12];
    int d = 0;
    unsigned v = (unsigned)irseq;
    do {
        digits[d++] = (char)('0' + (int)(v % 10));
        v /= 10;
    } while (v);
    if (n + (size_t)d + 6 > cap)
        return 0;
    memcpy(buf, frame_root, n);
    buf[n++] = '/';
    buf[n++] = '[';
    while (d)
        buf[n++] = digits[--d];
    buf[n++] = ',';
    buf[n++] = '0';
    buf[n++] = ']';
    buf[n] = 0;
    return n;
}
char *kvlangKeytreeMember(const char *base, const char *name);
char *kvlangKeytreeLibFunc(const char *pkg, const char *name);
char *kvlangKeytreeRwir(const char *opcode);
const char *kvlangKeytreeCanonicalOp(const char *opcode);
bool kvlangKeytreeValidSegment(const char *s);
char *kvlangKeytreeCheckWriteKey(const char *vtid, const char *key);
char *kvlangKeytreeSysRwirBackendRoot(void);
char *kvlangKeytreeSysRwirBackend(const char *name);
char *kvlangKeytreeSysRwirBackendOp(const char *name, const char *opcode);
char *kvlangKeytreeSysRwirBackendCommand(const char *name);
char *kvlangKeytreeSysRwirBackendStatus(const char *name);
char *kvlangKeytreeSysRwirBackendLoad(const char *name);
char *kvlangKeytreeSysRwirBackendHeartbeat(const char *name);
char *kvlangKeytreeSysRwirBackendCategoryRoot(const char *name);
char *kvlangKeytreeSysTask(const char *task_id, const char *field);
char *kvlangKeytreeDoneRwir(const char *task_id);
char *kvlangKeytreeLibSignature(const char *opcode);
void kvlangKeytreeVthread(const char *vtid, char *out, size_t cap);
void kvlangKeytreeVthreadSlot(const char *vtid, const char *frame, int i, int j,
                              char *out, size_t cap);
void kvlangKeytreeVthreadPc(const char *vtid, char *out, size_t cap);
void kvlangKeytreeVthreadStatus(const char *vtid, char *out, size_t cap);
void kvlangKeytreeVthreadMessage(const char *vtid,
                                       char *out, size_t cap);
void kvlangKeytreeVthreadDebugger(const char *vtid, char *out, size_t cap);
void kvlangKeytreeFrameCallPc(const char *root, char *out, size_t cap);
void kvlangKeytreeFrameReturnPc(const char *root, char *out, size_t cap);
void kvlangKeytreeFrameReadOnly(const char *root, char *out, size_t cap);
bool kvlangKeytreeIsEntryPc(const char *pc);


#define OP_CALL "call"
#define OP_RETURN "return"
#define OP_BR "br"
#define OP_GOTO "goto"
#define OP_ASSIGN "assign"
#define OP_COPY "="

enum {
    OPID_notinmyrwircaps = -1,
};

int kvlangBuiltinCapabilityIndex(const char *opcode);
bool kvlangBuiltinLoadWriteValue(int opcode_id);

static inline int kvlangOpClassify(const char *op) {
    int n = kvlangBuiltinCapabilityIndex(op);
    return n >= 0 ? n : OPID_notinmyrwircaps;
}

typedef struct kvspaceKeyOff kvspaceKeyOff;

typedef struct {
    char *name;
    char *type;
    bool is_address;
    kvlangXvalue_t value;
} kvlangParam_t;

typedef struct {
    char *opcode;
    int opcode_id;
    bool typed_core;
    kvlangParam_t *reads;
    int read_count;
    kvlangParam_t *writes;
    int write_count;
    kvspaceKeyOff **write_offs;
} kvlangRwirInst_t;

__attribute__((visibility("hidden"))) size_t
kvlangRwirNextPcFromPrefix(const char *prefix, size_t plen, int irseq, char *buf,
                           size_t cap);
size_t kvlangRwirNextPcBuffer(const char *pc, char *buf,
                              size_t cap);
int kvlangRwirExtractAddress(const char *coord);
int kvlangRwirDecode(kvspace_t *kv, const char *link_base, const char *pc,
                     kvlangRwirInst_t *out, char *err, uint32_t err_cap);
void kvlangRwirInstructionFree(kvlangRwirInst_t *inst);
int kvlangRwirOperandParse(kvspace_t *kv, const char *link_base,
                           const char *slot, char **out_descriptor,
                           bool *out_is_literal, bool *out_is_absolute_key,
                           kvlangXvalue_t *out_literal, char **out_type,
                           char *err, uint32_t err_cap);
char *kvlangRwirOperandTarget(kvspace_t *kv, const char *frame_root,
                              const char *descriptor);
int kvlangHandoffExternalRwir(kvspace_t *kv, const char *vtid, const char *pc,
                              kvlangRwirInst_t *inst);
#ifdef KV_COUNT
extern unsigned long kvCNarrow, kvCCompare;
#ifdef KV_COUNT
extern unsigned long kvCSpec, kvCGen;
extern unsigned long kvCBodyFast, kvCBodyFallback;
extern unsigned long kvCBodyCells, kvCBodyCellsMax;
extern unsigned long kvCBodyCapAttempt, kvCBodyCapOk;
extern unsigned long kvCReadViewProm, kvCReadViewDemote, kvCReadViewHit;
#endif
#endif
bool kvlangNotInMyRwirCaps(kvspace_t *kv, const char *opcode);


void kvlangVthreadGet(kvspace_t *kv, const char *vtid, char **pc,
                      char **status);
void kvlangVthreadPcGet(kvspace_t *kv, const char *vtid, char **pc);
void kvlangVthreadStatusGet(kvspace_t *kv, const char *vtid, char **status);
struct kvspaceKeyOff {
    kvspace_t *kvspace;
    const char *key;
    kvspaceRef_t off;
    bool resolved;
    kvspaceXvalueBodyView_t view;
    bool view_ok;
    void *fast;
};

void kvspaceKeyOffBind(kvspaceKeyOff *ko, kvspace_t *kvspace, const char *key);
bool kvspaceKeyOffRead(kvspaceKeyOff *ko, char *out, size_t cap);
int kvspaceKeyOffSet(kvspaceKeyOff *ko, const uint8_t *val, uint32_t len,
                     char *err, uint32_t err_cap);
int kvlangVthreadSet(kvspace_t *kv, const char *vtid, const char *pc,
                     const char *status);
int kvlangVthreadSetDone(kvspace_t *kv, const char *vtid, const char *ret);
void kvlangVthreadSetError(kvspace_t *kv, const char *vtid, const char *pc,
                           const char *msg);

#define KVLANG_DELEGATE_OK 0
#define KVLANG_DELEGATE_ERR -1
#define KVLANG_DELEGATE_LOCAL 1

bool kvlangDispatchIsDelegatedOp(kvspace_t *kv, const char *opcode);
int kvlangDispatchDelegate(kvspace_t *kv, const char *vtid, const char *pc,
                           kvlangRwirInst_t *inst);
void kvlangDispatchSetDefaultTimeoutNanoseconds(int64_t ns);


typedef struct {
    int irseq;
    bool dirty;
    bool jump;
    char prefix[KV_KEY_MAX];
    int prefix_len;
    bool prefix_ok;
} kvlangExecCursor;

typedef struct {
    kvspace_t *kvspace;
    const char *vthread_id;
    const char *pc;
    kvlangRwirInst_t *instruction;
    char **yield_pc;
    const char *frame_root;
    const char *
        status_known;
    bool persist_failed;
    uint32_t *addr_epoch;
    char *pc_out;
    size_t pc_out_cap;
    bool pc_feedback;
    struct kvspaceKeyOff *pc_off;
    struct kvspaceKeyOff *status_off;
    const void *row;
    const void *bind;
    void *pc_view_state;
    int mode;
    char **out_pc;
    kvlangExecCursor *cursor;
} kvlangFrame_t;

static inline kvlangScalar_t kvlangScalarOf(const kvlangFrame_t *f,
                                                 const kvlangXvalue_t *v,
                                                 int kid) {
#ifdef KV_DEBUG_TYPES
    (void)f;
    (void)kid;
    return kvlangXvalueScalar(v);
#else
    if (f->instruction && f->instruction->typed_core) {
        kvlangScalar_t s;
        if (!kvlangXvalueScalarTyped(v, kid, &s))
            kvlangDie("typed %s: None operand",
                      f->instruction->opcode ? f->instruction->opcode : "?");
        return s;
    }
    return kvlangXvalueScalar(v);
#endif
}

#ifndef NDEBUG
static inline void kvlangSpecCheckDeclared(const kvlangFrame_t *f, int i,
                                           int actual_kind, int kid) {
    if (!f->instruction || i >= f->instruction->read_count)
        return;
    const char *t = f->instruction->reads[i].type;
    if (!t || !t[0] || strchr(t, '|'))
        return;
    if (kvlangLangtypeId(t, strlen(t)) == kid && actual_kind != kid)
        kvlangDie("specialized %s: operand %d kind %d != declared %s",
                  f->instruction->opcode, i, actual_kind, t);
}
#else
#define kvlangSpecCheckDeclared(f, i, actual_kind, kid) ((void)0)
#endif

#ifdef KV_DEBUG_TYPES
static inline void kvlangSpecCheckTyped(const kvlangFrame_t *f, int i,
                                        int actual_kind, int kid) {
    if (f->instruction && f->instruction->typed_core && actual_kind != kid)
        kvlangDie("typed %s: operand %d kind %d != manifest %d",
                  f->instruction->opcode, i, actual_kind, kid);
}
#else
#define kvlangSpecCheckTyped(f, i, actual_kind, kid) ((void)0)
#endif

__attribute__((visibility("hidden"))) int
kvlangBuiltinWriteResultTyped(kvlangFrame_t *f, const kvlangXvalue_t *v,
                              const char *kind);

__attribute__((visibility("hidden"))) int
kvlangCoerceAssign(kvlangFrame_t *f, const char *type, const kvlangXvalue_t *v,
                   uint8_t *buf, size_t cap, kvlangXvalue_t *out);
__attribute__((visibility("hidden"))) int
kvlangCoerceAll(kvlangFrame_t *f, const char *type, const kvlangXvalue_t *in,
                int n, uint8_t (*bufs)[64], kvlangXvalue_t *out);
__attribute__((visibility("hidden"))) int
kvlangBuiltinWriteBody(kvlangFrame_t *f, const char *kind, const uint8_t *raw,
                       uint32_t len);

void kvlangVthreadNextPc(kvlangFrame_t *f, const char *pc, const char *status);

bool kvlangNotInMyCaps(const char *opcode);
bool kvlangBuiltinNumericOp(const char *opcode);
__attribute__((visibility("hidden"))) void kvlangBodyInvalidate(const char *key);
__attribute__((visibility("hidden"))) void
kvlangBodyInvalidateKind(const char *key, const uint8_t *langtype,
                         uint32_t langtype_len);
__attribute__((visibility("hidden"))) void
kvlangBodyInvalidateTree(const char *prefix);

static inline size_t kvlangSubtreeBaseLen(const char *prefix) {
    size_t n = strlen(prefix);
    if (n >= 1 && prefix[n - 1] == '/')
        return n - 1;
    if (n >= MEMBER_SEP_LEN &&
        memcmp(prefix + n - MEMBER_SEP_LEN, MEMBER_SEP, MEMBER_SEP_LEN) == 0)
        return n - MEMBER_SEP_LEN;
    return n;
}
static inline bool kvlangKeyInSubtree(const char *key, const char *base,
                                      size_t base_len) {
    if (strncmp(key, base, base_len) != 0)
        return false;
    const char *r = key + base_len;
    return r[0] == 0 || r[0] == '/' ||
           strncmp(r, MEMBER_SEP, MEMBER_SEP_LEN) == 0 ||
           strncmp(r, RUNTIME_MEMBER_SEP, sizeof RUNTIME_MEMBER_SEP - 1) == 0;
}

typedef int (*kvlangBuiltinFn)(kvlangFrame_t *f);
typedef struct {
    const char *opcode;
    kvlangBuiltinFn fn;
    bool load_write_value;
    const char *result_kind;
    uint32_t result_width;
} kvlangRwirCap;

__attribute__((visibility("hidden"))) const kvlangRwirCap *kvlangRwirCaps(void);
__attribute__((visibility("hidden"))) int kvlangRwirRouteId(void);
__attribute__((visibility("hidden"))) int kvlangKvcpuRoute(kvlangFrame_t *f);
int kvlangBuiltinExecuteCopy(kvlangFrame_t *f);
int kvlangControlCall(kvlangFrame_t *f);
int kvlangControlReturn(kvlangFrame_t *f);
int kvlangControlGoto(kvlangFrame_t *f);
int kvlangControlBr(kvlangFrame_t *f);
void kvlangBuiltinResolveReadValue(kvspace_t *kv, const char *frame_root,
                                   const char *name, const kvlangXvalue_t *val,
                                   kvlangXvalue_t *out);
char *kvlangBuiltinResolveWriteSlot(kvspace_t *kv, const char *frame_root,
                                    const char *name);
int kvlangBuiltinCheckMemoryHead(kvspace_t *kv, const char *frame_root,
                                 const char *base);
char *kvlangBuiltinResolveReadKey(kvspace_t *kv, const char *frame_root,
                                  const char *name, const kvlangXvalue_t *val);
void kvlangDisplay(const kvlangXvalue_t *v,
                   char **out);


typedef enum { KVMODE_WATCH = 0, KVMODE_RETURN = 1 } kvmode_t;

int kvlangKvcpuExecuteMode(kvspace_t *kv, const char *pc, kvmode_t mode,
                           char **out_pc);
int kvlangKvcpuExecute(kvspace_t *kv,
                       const char *pc);
char *kvlangKvcpuBootstrap(kvspace_t *kv, const char *vtid,
                           const char *funcname, const char *const *args,
                           int nargs);
int kvlangKvcpuDynamicCall(kvlangFrame_t *f, const char *funckey);
char *kvlangVthreadSpawn(kvspace_t *kv, const char *funcname,
                         const char *const *args, int nargs);
int kvlangRuntimeRunVthreadId(kvspace_t *kv, const char *vid, char **ret,
                              char *err, uint32_t err_cap);
int kvlangRuntimeExecuteKvspace(kvspace_t *kv, const char *funcname,
                                const char *const *args, int nargs, char **ret,
                                char *err, uint32_t err_cap);


void kvlangLogDebug(const char *fmt, ...);
extern __attribute__((visibility("hidden"))) int kvlangLogDebugOn;
#define KV_LOG_DEBUG(...)                                                      \
    do {                                                                       \
        if (kvlangLogDebugOn)                                                  \
            kvlangLogDebug(__VA_ARGS__);                                       \
    } while (0)
void kvlangLogInfo(const char *fmt, ...);
void kvlangLogError(const char *fmt, ...);
