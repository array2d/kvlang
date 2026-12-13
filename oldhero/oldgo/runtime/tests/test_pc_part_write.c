#include "runtime_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                               \
    do {                                                                       \
        if (!(c)) {                                                            \
            failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
        }                                                                      \
    } while (0)

static void mkpc(char *out, size_t len) {
    static const char *pre = "/vthread/1/[";
    size_t p = strlen(pre);
    memcpy(out, pre, p);
    for (size_t i = p; i + 1 < len; i++)
        out[i] = (char)('0' + (i % 10));
    out[len - 1] = ']';
    out[len] = 0;
}

static void check_slot(kvspace_t *kv, const char *key, const char *s,
                       bool strict_tail) {
    uint32_t len = (uint32_t)strlen(s);
    kvlangXvalue_t v;
    kvlangXvalueZero(&v);
    CHECK(kvlangKvspaceGetOne(kv, key, &v) == 0);
    CHECK(v.length >= KVSPACE_XVALUE_HEAD_LEN);
    kvspaceXvalueHead xh;
    memcpy(&xh, v.bytes, sizeof xh);
    CHECK(xh.storetype == KVSPACE_XVALUE_ST_SLACK);
    CHECK(kvspaceXvalueHeadLen(&xh) == (uint64_t)len);
    uint8_t *ref = NULL;
    uint64_t rl = 0;
    CHECK(kvspaceXvalueHeadNewSlack((const uint8_t *)s, len, len, "", &ref,
                                    &rl) == 0);
    CHECK(v.length == (uint32_t)rl);
    size_t prefix = KVSPACE_XVALUE_HEAD_LEN + len;
    CHECK(prefix <= (size_t)rl && memcmp(v.bytes, ref, prefix) == 0);
    if (strict_tail)
        CHECK(memcmp(v.bytes, ref, (size_t)rl) == 0);
    uint8_t *d = NULL;
    uint32_t got = 0;
    CHECK(kvspaceGetPart(kv->handle, key, KVSPACE_XVALUE_HEAD_LEN, len, &d,
                         &got) == 0 &&
          got == len && memcmp(d, s, len) == 0);
    free(ref);
}

static void write_pc(kvspace_t *kv, kvspaceKeyOff *ko, const char *s) {
    kvlangFrame_t f;
    memset(&f, 0, sizeof f);
    f.kvspace = kv;
    f.vthread_id = "t";
    f.pc_off = ko;
    f.status_known = "running";
    kvlangVthreadNextPc(&f, s, "running");
    CHECK(!f.persist_failed);
}

int main(void) {
    char dir[] = "/tmp/kvlang-pc-part-XXXXXX";
    char dsn[256];
    if (!mkdtemp(dir))
        return 1;
    const char *scheme = getenv("KVLANG_TEST_SCHEME");
    snprintf(dsn, sizeof dsn, "%s://%s/s", scheme ? scheme : "shm", dir);
    bool shm = strncmp(dsn, "shm://", 6) == 0;
    kvspace_t *kv = kvlangKvspaceConnect(dsn);
    if (!kv)
        return 2;
    char key[KV_KEY_MAX], key_b[KV_KEY_MAX];
    kvlangKeytreeVthreadPc("a", key, sizeof key);
    kvlangKeytreeVthreadPc("b", key_b, sizeof key_b);
    kvspaceKeyOff ko, ko_b;
    kvspaceKeyOffBind(&ko, kv, key);
    kvspaceKeyOffBind(&ko_b, kv, key_b);

    static const size_t lens[] = {8,   9,   10,  9,   39,  40,  41,  99,
                                  100, 101, 99,  255, 256, 257, 20,  9};
    char s[KV_KEY_MAX], sb[KV_KEY_MAX];
    for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        mkpc(s, lens[i]);
        write_pc(kv, &ko, s);
        check_slot(kv, key, s, !shm);
        mkpc(sb, 16);
        write_pc(kv, &ko_b, sb);
        check_slot(kv, key_b, sb, !shm);
        write_pc(kv, &ko, s);
        check_slot(kv, key, s, !shm);
    }
    static const char *utf8_pcs[] = {
        "/vthread/1/[1]/[2,0]·中文",
        "/vthread/1/[1]/[2,0]·é€𝄞",
        "/vthread/1/[1]/[2,0]·ascii与混合",
    };
    for (size_t i = 0; i < sizeof utf8_pcs / sizeof utf8_pcs[0]; i++) {
        write_pc(kv, &ko, utf8_pcs[i]);
        check_slot(kv, key, utf8_pcs[i], !shm);
    }

    kvlangKvspaceDisconnect(kv);
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("ok: pc part-write (%s)\n", scheme ? scheme : "shm");
    return 0;
}
