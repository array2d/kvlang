#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <kvspace/kvspace.h>
#include "../include/kvlang/layout.h"

static int failures;

#define CHECK(condition, ...)                                                  \
    do {                                                                       \
        if (!(condition)) {                                                    \
            failures++;                                                        \
            fprintf(stderr, "  FAIL %s:%d: ", __FILE__, __LINE__);             \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
        }                                                                      \
    } while (0)

typedef int (*define_rwkernel_fn)(const char *dsn, const char *opcode,
                              const char *const *read_langtypes,
                              uint32_t read_count,
                              const char *const *write_langtypes,
                              uint32_t write_count, const uint8_t *read_flags, const uint8_t *write_flags,
                              int variadic, char *err, uint32_t err_cap);

typedef void *(*connect_fn)(const char *dsn);
typedef void (*close_fn)(void *h);
typedef int (*resolve_fn)(void *h, const void *key, uint64_t length, const kvspace_anchor_t *anchor, kvspace_key_format_t format,
                          uint64_t *out_offset);
typedef uint8_t *(*inproc_fn)(void *h);

static define_rwkernel_fn define_rwkernel;
static connect_fn kv_connect;
static close_fn kv_close;
static resolve_fn kv_resolve;
static inproc_fn kv_inproc;

#define HEAD_LEN 16u

static uint64_t read_wire(void *h, const char *key, uint8_t *out, uint64_t cap) {
    uint64_t off = 0;
    if (kv_resolve(h, key, strlen(key), NULL, KVSPACE_TEXT_STRICT, &off) != KVSPACE_OK)
        return 0;
    uint8_t *base = kv_inproc(h);
    if (!base)
        return 0;
    const uint8_t *wire = base + off;
    uint64_t body_len = 0;
    for (int i = 7; i >= 0; i--)
        body_len = (body_len << 8) | wire[i];
    uint32_t attrs_len = (uint32_t)wire[8] | ((uint32_t)wire[9] << 8);
    uint64_t total = HEAD_LEN + body_len + attrs_len;
    if (total > cap)
        return 0;
    memcpy(out, wire, (size_t)total);
    return total;
}

static uint64_t body_of(const uint8_t *wire, uint64_t total, const uint8_t **body) {
    if (total < HEAD_LEN) {
        *body = NULL;
        return 0;
    }
    uint64_t body_len = 0;
    for (int i = 7; i >= 0; i--)
        body_len = (body_len << 8) | wire[i];
    *body = wire + HEAD_LEN;
    return body_len;
}

static void expect_slot(void *kv, const char *key, const char *want, uint8_t flags, int *line) {
    uint8_t wire[512];
    uint64_t total = read_wire(kv, key, wire, sizeof wire);
    *line = __LINE__;
    if (total == 0) {
        CHECK(0, "%s: 读不到（resolve 失败或后端非映射）", key);
        return;
    }
    const uint8_t *body = NULL;
    uint64_t body_len = body_of(wire, total, &body);
    if (body_len != strlen(want) + 2 || body[0] != flags || memcmp(body + 1, want, strlen(want) + 1)) {
        CHECK(0, "%s: body 应为 \"%s\"，实际 %.*s（%llu 字节）", key, want,
              (int)body_len, body ? (const char *)body : "", (unsigned long long)body_len);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <libkvlanglayout.so> <libkvspace.so>\n", argv[0]);
        return 2;
    }
    void *layout_dl = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!layout_dl) {
        fprintf(stderr, "dlopen layout 失败: %s\n", dlerror());
        return 2;
    }
    define_rwkernel = (define_rwkernel_fn)dlsym(layout_dl, "kvlangLayoutDefineRwkernel");
    if (!define_rwkernel) {
        fprintf(stderr, "layout 未导出 kvlangLayoutDefineRwkernel\n");
        return 2;
    }
    void *kv_dl = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!kv_dl) {
        fprintf(stderr, "dlopen kvspace 失败: %s\n", dlerror());
        return 2;
    }
    kv_connect = (connect_fn)dlsym(kv_dl, "kvspaceConnect");
    kv_close = (close_fn)dlsym(kv_dl, "kvspaceClose");
    kv_resolve = (resolve_fn)dlsym(kv_dl, "kvspaceResolveOffset");
    kv_inproc = (inproc_fn)dlsym(kv_dl, "kvspaceXvalueInProcessAddress");
    if (!kv_connect || !kv_close || !kv_resolve || !kv_inproc) {
        fprintf(stderr, "kvspace 缺少所需符号\n");
        return 2;
    }

    char dsn[256];
    snprintf(dsn, sizeof dsn, "shm:///tmp/kvlang_layout_defrwkernel_%ld.shm", (long)getpid());
    char err[512];

    const char *reads1[] = {"int64"};
    const char *writes1[] = {"int64"};
    const char *pointer[] = {"*int64"};
    CHECK(define_rwkernel(dsn, "t/_", reads1, 1, writes1, 1, NULL, NULL, 0, err, sizeof err) == -1,
          "读写码名称末段不能仅为 _");
    CHECK(define_rwkernel(dsn, "t/_f", pointer, 1, writes1, 1, NULL, NULL, 0, err, sizeof err) == -1,
          "读写码形参必须声明目标值类型");
    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t/_f", reads1, 1, writes1, 1, NULL, NULL, 0, err, sizeof err) == 0,
          "基本声明应成功: %s", err);

    {
        void *kv = kv_connect(dsn);
        CHECK(kv != NULL, "connect 失败");
        if (kv) {
            int line = 0;
            expect_slot(kv, "/lib/t/_f/.param/@[2]int32:0,-1", "int64", 0, &line);
            expect_slot(kv, "/lib/t/_f/.param/@[2]int32:0,1", "int64", 0, &line);
            kv_close(kv);
        }
    }

    {
        void *kv = kv_connect(dsn);
        if (kv) {
            uint8_t wire[512];
            uint64_t total = read_wire(kv, "/lib/t/_f", wire, sizeof wire);
            CHECK(total != 0, "/lib/t/_f 路由头读不到");
            if (total) {
                const uint8_t *body = NULL;
                uint64_t bl = body_of(wire, total, &body);
                CHECK(bl > 0, "/lib/t/_f 路由头 body 不该为空");
            }
            kv_close(kv);
        }
    }

    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "", reads1, 1, writes1, 1, NULL, NULL, 0, err, sizeof err) == -1,
          "空 opcode 应返回 -1");
    CHECK(err[0] != '\0', "空 opcode 应写 err");

    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t//_bad", reads1, 1, writes1, 1, NULL, NULL, 0, err, sizeof err) == -1,
          "opcode 含空路径段 应返回 -1（err=%s）", err);
    CHECK(err[0] != '\0', "opcode 含空路径段 应写 err");

    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t/_null", NULL, 2, writes1, 1, NULL, NULL, 0, err, sizeof err) == -1,
          "read_count=2 但数组为 NULL 应返回 -1（err=%s）", err);

    const char *reads_v2[] = {"[]char/utf8"};
    const char *writes_v2[] = {"int64"};
    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t/_f", reads_v2, 1, writes_v2, 1, NULL, NULL, 0, err, sizeof err) == 0,
          "重复声明应幂等成功: %s", err);
    {
        void *kv = kv_connect(dsn);
        if (kv) {
            int line = 0;
            expect_slot(kv, "/lib/t/_f/.param/@[2]int32:0,-1", "[]char/utf8", 0, &line);
            kv_close(kv);
        }
    }

    const char *writes3[] = {"int64"};
    const uint8_t optional[] = {KVLANG_PARAMETER_OPTIONAL};
    const uint8_t update[] = {KVLANG_PARAMETER_OPTIONAL | KVLANG_PARAMETER_READ_WRITE};
    CHECK(define_rwkernel(dsn, "t/_ip", reads1, 1, writes3, 1, update, NULL, 0, err, sizeof err) == -1,
          "读参不能标记 rW");
    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t/_ip", reads1, 1, writes3, 1, optional, update, 0, err, sizeof err) == 0,
          "带 rW 的声明应成功: %s", err);
    {
        void *kv = kv_connect(dsn);
        if (kv) {
            int line = 0;
            expect_slot(kv, "/lib/t/_ip/.param/@[2]int32:0,-1", "int64", optional[0], &line);
            expect_slot(kv, "/lib/t/_ip/.param/@[2]int32:0,1", "int64", update[0], &line);
            kv_close(kv);
        }
    }

    const uint8_t required_read = KVLANG_PARAMETER_REQUIRED_READ;
    const uint8_t conditional_write = KVLANG_PARAMETER_CONDITIONAL_WRITE;
    CHECK(define_rwkernel(dsn, "t/_invalid", reads1, 1, writes1, 1, &conditional_write, NULL, 0, err, sizeof err) == -1,
          "读参不能标记 w");
    CHECK(define_rwkernel(dsn, "t/_invalid", reads1, 1, writes1, 1, NULL, &required_read, 0, err, sizeof err) == -1,
          "写参不能只声明 R");
    const char *write_types[] = {"int64", "int64", "int64", "int64"};
    const uint8_t write_flags[] = {
        conditional_write, KVLANG_PARAMETER_READ_WRITE | conditional_write,
        KVLANG_PARAMETER_READ_WRITE | conditional_write | required_read, KVLANG_PARAMETER_READ_WRITE | required_read
    };
    CHECK(define_rwkernel(dsn, "t/_effects", reads1, 1, write_types, 4, &required_read, write_flags, 0, err, sizeof err) == 0,
          "声明 R、w、rw、Rw、RW 失败: %s", err);
    {
        void *library = kv_connect(dsn);
        CHECK(library, "未能打开参数表");
        if (library) {
            int line = 0;
            expect_slot(library, "/lib/t/_effects/.param/@[2]int32:0,-1", "int64", required_read, &line);
            for (int index = 0; index < 4; ++index) {
                char path[64];
                snprintf(path, sizeof path, "/lib/t/_effects/.param/@[2]int32:0,%d", index + 1);
                expect_slot(library, path, "int64", write_flags[index], &line);
            }
            kv_close(library);
        }
    }
    const char *reads_multi[] = {"int64", "[]char/utf8"};
    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t/_va", reads_multi, 2, writes1, 1, NULL, NULL, 1, err, sizeof err) == 0,
          "变参声明应成功: %s", err);
    {
        void *kv = kv_connect(dsn);
        if (kv) {
            int line = 0;
            expect_slot(kv, "/lib/t/_va/.param/@[2]int32:0,-1", "int64", 0, &line);
            expect_slot(kv, "/lib/t/_va/.param/@[2]int32:0,-2", "[]char/utf8", 16, &line);
            kv_close(kv);
        }
    }

    memset(err, 0, sizeof err);
    CHECK(define_rwkernel(dsn, "t/_va", reads_v2, 1, NULL, 0, NULL, NULL, 0, err, sizeof err) == 0,
          "缩短声明失败 %s", err);
    {
        void *kv = kv_connect(dsn);
        CHECK(kv, "重新连接失败");
        if (kv) {
            int line = 0;
            expect_slot(kv, "/lib/t/_va/.param/@[2]int32:0,-1", "[]char/utf8", 0, &line);
            const char *removed[] = {"/lib/t/_va/.param/@[2]int32:0,-2", "/lib/t/_va/.param/@[2]int32:0,1"};
            for (unsigned index = 0; index < sizeof removed / sizeof *removed; ++index) {
                uint64_t offset;
                CHECK(kv_resolve(kv, removed[index], strlen(removed[index]), NULL, KVSPACE_TEXT_STRICT, &offset) == -ENOENT,
                      "旧参数未清除 %s", removed[index]);
            }
            kv_close(kv);
        }
    }

    CHECK(define_rwkernel(dsn, "t/_vb", NULL, 0, NULL, 0, NULL, NULL, 1, err, sizeof err) == -1,
          "无读参却声明变参应返回 -1（err=%s）", err);

    const char *suffixes[] = {"", ".values.head", ".values.body"};
    for (size_t index = 0; index < sizeof suffixes / sizeof *suffixes; ++index) {
        char path[272];
        snprintf(path, sizeof path, "%s%s", dsn + strlen("shm://"), suffixes[index]);
        unlink(path);
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("ok");
    return 0;
}
