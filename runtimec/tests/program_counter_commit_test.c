/*
 * `‥pc` 提交有两条路径：槽已成形时**原地覆盖 8 字节值体**，否则**整值写**。
 * 调用方不区分它们，所以两条路径落进存储的字节必须相同。
 *
 * 判据（每条都能独立失败）：
 *   1. 键不存在 → 提交把槽建出来，整条 wire 与上游构造器编出的规范 wire
 *      逐字节相同；读回的位置与写入相等。
 *   2. 槽已成形 → 再提交一个不同的位置：整条 wire 仍与规范 wire 逐字节相同，
 *      且值区偏移没变（同一个 box）。
 *   3. **反向对照**——槽存在但形状不符，提交必须把它修回规范 wire。六种槽，
 *      **每种只差一项**，各钉住形状判据里的一条：
 *        body 太窄 / body 太宽（langtype 是对的）       → body 宽度
 *        等长的另一个 langtype（宽度、attr 长度都对）   → langtype 内容
 *        没有 langtype / 规范形状之后多一条 attr        → attr 区长度
 *        langtype 只有前 5 个字符，其后 3 个字节是残留  → langtype 长度
 *      原地路径若在这些槽上照写 8 字节：太窄的写穿进 attr，其余的留着错的
 *      head 或 attr——每一种都与规范 wire 不等。没有这一条，「原地路径不验
 *      形状」也能让 1、2 通过；每种若同时差两项，判据删掉一条也照样全绿
 *      （逐条删判据实测过：每删一条，恰好对应的那种槽变红）。
 *   4. 负 ordinal 被拒，槽里的字节一个不动。
 *   5. 两个 vthread 各写各的：写 A 不改 B。
 *
 * 期望值（规范 wire）由上游 `kvlangXvalueHeadNewSlack` 现编，不从被测代码里读。
 */

/* getpid / mkdir / rmdir 是 POSIX：本工程 `-std=c11` 关闭扩展，必须显式要。
 * 放在所有 include 之前——特性宏晚于系统头就无效。 */
#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <kvlang/xvalue.h>

#include "contract/allocator.h"
#include "contract/error.h"
#include "contract/kvspace_access.h"
#include "contract/kvspace_interface.h"
#include "contract/program_counter.h"
#include "contract/view.h"

#define TEST_COUNTER_LANGTYPE "[2]int32"
#define TEST_COUNTER_BODY_SIZE 8U
/* 一个语言层没有定义的 attr 编号：只用来在 attr 区里多占一条记录。 */
#define TEST_OTHER_ATTR_TAG 9U
#define TEST_SHAPE_RECORD_LIMIT 2U

static int g_failures = 0;

static void check(int condition, const char *message) {
    if (!condition) {
        printf("[FAIL] %s\n", message);
        ++g_failures;
    }
}

static void *test_allocate(void *context, size_t size, size_t alignment) {
    (void)context;
    (void)alignment;
    return malloc(size);
}

static void test_deallocate(void *context, void *allocation, size_t size,
                            size_t alignment) {
    (void)context;
    (void)size;
    (void)alignment;
    free(allocation);
}

/* 位置的 8 字节值体：`[stackid:i32 LE][s0:i32 LE]`。写死在测试里，不调被测代码。 */
static void encode_counter(runtimec_program_counter_t counter,
                           uint8_t *output_body) {
    const uint32_t stack_bits = (uint32_t)counter.stack_identifier;
    const uint32_t ordinal_bits = (uint32_t)counter.source_instruction_ordinal;

    for (size_t index = 0U; index < 4U; ++index) {
        output_body[index] = (uint8_t)((stack_bits >> (8U * index)) & 0xFFU);
        output_body[4U + index] =
            (uint8_t)((ordinal_bits >> (8U * index)) & 0xFFU);
    }
}

static runtimec_program_counter_t make_counter(int32_t stack_identifier,
                                               int32_t ordinal) {
    runtimec_program_counter_t counter;

    counter.stack_identifier = stack_identifier;
    counter.source_instruction_ordinal = ordinal;
    return counter;
}

/* 存储里这个键此刻的整条 wire 是否就是 `counter` 的规范 wire。 */
static bool slot_is_canonical(void *handle, const char *key,
                              runtimec_program_counter_t counter) {
    uint8_t body[TEST_COUNTER_BODY_SIZE];
    uint8_t *expected = NULL;
    uint64_t expected_size = 0U;
    const uint8_t *stored = NULL;
    uint32_t stored_size = 0U;
    bool same = false;

    encode_counter(counter, body);
    if (kvlangXvalueHeadNewSlack(body, sizeof(body), TEST_COUNTER_LANGTYPE,
                                 &expected, &expected_size) != 0 ||
        expected == NULL) {
        return false;
    }
    if (runtimec_kvspace_read_wire(handle, key, &stored, &stored_size) &&
        stored != NULL && (uint64_t)stored_size == expected_size) {
        same = memcmp(stored, expected, (size_t)expected_size) == 0;
    }
    free(expected);
    return same;
}

static uint64_t slot_offset(void *handle, const char *key) {
    uint64_t value_offset = UINT64_MAX;
    char message[128];

    if (kvspaceResolveOffset(handle, key, 0U, &value_offset, message,
                             (uint32_t)sizeof(message)) != 0) {
        return UINT64_MAX;
    }
    return value_offset;
}

/* 存储里这个键此刻的 attr 区字节数。 */
static uint64_t slot_attr_size(void *handle, const char *key) {
    const uint8_t *stored = NULL;
    uint32_t stored_size = 0U;
    kvspaceXvalueHead head;

    if (!runtimec_kvspace_read_wire(handle, key, &stored, &stored_size) ||
        stored == NULL || stored_size < KVSPACE_XVALUE_HEAD_LEN) {
        return UINT64_MAX;
    }
    memcpy(&head, stored, sizeof(head));
    return (uint64_t)kvspaceXvalueHeadAttrsLen(&head);
}

/* 一条 attr 记录：编号 + 文本数据。`data == NULL` 表示「这一格不用」。 */
typedef struct test_record {
    uint8_t tag;
    const char *data;
} test_record_t;

/* 一种槽形状：body 宽度 + 按顺序排的 attr 记录。 */
typedef struct test_shape {
    size_t body_size;
    test_record_t records[TEST_SHAPE_RECORD_LIMIT];
} test_shape_t;

/*
 * 把键写成给定形状。wire 由上游拼：无 attr 的构造器起头，再逐条 `SetAttr`
 * 追加——测试自己不摆 attr 字节。
 */
static bool write_shape(void *handle, const char *key,
                        const test_shape_t *shape) {
    uint8_t body[32];
    uint8_t *wire = NULL;
    uint64_t wire_size = 0U;
    uint8_t shaped[128];
    uint64_t shaped_size = 0U;
    char message[128];

    memset(body, 0xA5, sizeof(body));
    if (shape->body_size > sizeof(body) ||
        kvlangXvalueHeadNewSlack(body, (uint64_t)shape->body_size, NULL, &wire,
                                 &wire_size) != 0 ||
        wire == NULL || wire_size > sizeof(shaped)) {
        free(wire);
        return false;
    }
    memset(shaped, 0, sizeof(shaped));
    memcpy(shaped, wire, (size_t)wire_size);
    shaped_size = wire_size;
    free(wire);
    for (size_t index = 0U; index < TEST_SHAPE_RECORD_LIMIT; ++index) {
        const test_record_t *record = &shape->records[index];

        /* data 非 NULL 而长度为 0 是一条空记录；NULL 才是「不用」。 */
        if (record->data != NULL &&
            kvspaceXvalueSetAttr(shaped, sizeof(shaped), record->tag,
                                 (const uint8_t *)record->data,
                                 (uint16_t)strlen(record->data),
                                 &shaped_size) != 0) {
            return false;
        }
    }
    return runtimec_kvspace_write_wire(handle, key, shaped,
                                       (uint32_t)shaped_size, message,
                                       (uint32_t)sizeof(message));
}

/*
 * 存储里的 langtype 是不是「记录说 5 个字符，但数据起点往后 8 个字节仍然拼得出
 * 规范 langtype」——即末 3 个字节是上一条更长的值留在 attr 区之后的残留。
 * 这里有意多读 attr 区之后的 3 个字节：它们在上一次写的范围内，属于同一个 box。
 */
static bool slot_has_short_langtype_with_stale_tail(void *handle,
                                                    const char *key) {
    const uint8_t *stored = NULL;
    uint32_t stored_size = 0U;
    const uint8_t *langtype = NULL;

    return runtimec_kvspace_read_wire(handle, key, &stored, &stored_size) &&
           stored != NULL && kvlangXvalueHeadLangtype(stored, &langtype) == 5U &&
           langtype != NULL &&
           memcmp(langtype, TEST_COUNTER_LANGTYPE,
                  sizeof(TEST_COUNTER_LANGTYPE) - 1U) == 0;
}

static runtimec_status_t commit(runtimec_kvspace_access_t *access,
                                const char *vthread,
                                runtimec_program_counter_t counter) {
    runtimec_error_t error;

    runtimec_error_reset(&error);
    return runtimec_kvspace_access_write_program_counter(
        access, runtimec_string_view_from_c_string(vthread), counter, &error);
}

static bool read_back_equals(runtimec_kvspace_access_t *access,
                             const char *vthread,
                             runtimec_program_counter_t expected) {
    runtimec_program_counter_t counter = RUNTIMEC_PROGRAM_COUNTER_NONE;
    runtimec_error_t error;
    bool present = false;

    runtimec_error_reset(&error);
    return runtimec_kvspace_access_read_program_counter(
               access, runtimec_string_view_from_c_string(vthread), &counter,
               &present, &error) == RUNTIMEC_STATUS_SUCCESS &&
           present && counter.stack_identifier == expected.stack_identifier &&
           counter.source_instruction_ordinal ==
               expected.source_instruction_ordinal;
}

/* 提交之后槽必须是规范 wire，且读得回来。 */
static bool commit_repairs(runtimec_kvspace_access_t *access, void *handle,
                           const char *vthread, const char *key,
                           runtimec_program_counter_t counter) {
    return commit(access, vthread, counter) == RUNTIMEC_STATUS_SUCCESS &&
           slot_is_canonical(handle, key, counter) &&
           read_back_equals(access, vthread, counter);
}

/* shm 后端落五个文件；名单显式列出，与 `cli/kv_runner.c` 的清理同一份。 */
static void remove_store(const char *directory) {
    static const char *const files[] = {
        "store.shm", "store.shm.garb", "store.shm.gen",
        "store.shm.sbo.data", "store.shm.sbo.head",
    };
    char path[320];

    for (size_t ordinal = 0U; ordinal < sizeof(files) / sizeof(files[0]);
         ++ordinal) {
        snprintf(path, sizeof(path), "%s/%s", directory, files[ordinal]);
        (void)remove(path);
    }
    (void)rmdir(directory);
}

int main(void) {
    static const char first_vthread[] = "7";
    static const char first_key[] = "/vthread/7/‥pc";
    static const char second_vthread[] = "8";
    static const char second_key[] = "/vthread/8/‥pc";
    char directory[128];
    char data_source[256];
    void *handle = NULL;
    runtimec_kvspace_access_t *access = NULL;
    runtimec_kvspace_access_request_t request;
    runtimec_error_t error;

    /* 每次运行一套自己的 store：固定路径会撞上别的运行或旧布局留下的文件。 */
    snprintf(directory, sizeof(directory), "/tmp/runtimec-pc-commit-test-%d",
             (int)getpid());
    remove_store(directory);
    if (mkdir(directory, 0700) != 0) {
        printf("[FAIL] cannot create the store directory %s\n", directory);
        return 1;
    }
    snprintf(data_source, sizeof(data_source), "shm://%s/store.shm", directory);
    handle = kvspaceConnect(data_source);
    if (handle == NULL) {
        printf("[FAIL] cannot connect %s\n", data_source);
        remove_store(directory);
        return 1;
    }
    memset(&request, 0, sizeof(request));
    request.allocator.context = NULL;
    request.allocator.allocate = test_allocate;
    request.allocator.deallocate = test_deallocate;
    request.borrowed_kvspace_handle = handle;
    request.instance_identifier = 1U;
    runtimec_error_reset(&error);
    if (runtimec_kvspace_access_create(&request, &access, &error) !=
            RUNTIMEC_STATUS_SUCCESS ||
        access == NULL) {
        printf("[FAIL] cannot create the kvspace access\n");
        kvspaceClose(handle);
        remove_store(directory);
        return 1;
    }

    /* 1. 键不存在：整值写建槽。 */
    {
        const runtimec_program_counter_t counter = make_counter(1, 1);

        check(slot_offset(handle, first_key) == UINT64_MAX,
              "the counter key must be absent before the first commit");
        check(commit(access, first_vthread, counter) ==
                  RUNTIMEC_STATUS_SUCCESS,
              "the first commit must succeed");
        check(slot_is_canonical(handle, first_key, counter),
              "the first commit must store the canonical wire");
        check(read_back_equals(access, first_vthread, counter),
              "the first commit must read back unchanged");
    }

    /* 2. 槽已成形：值变、偏移不变、值体以外的字节不变。 */
    {
        const uint64_t offset_before = slot_offset(handle, first_key);
        const runtimec_program_counter_t counters[] = {
            make_counter(1, 2),
            make_counter(1, 0x01020304),
            make_counter(0x0A0B0C0D, 3),
            make_counter(0, 0),
            make_counter(INT32_MAX, INT32_MAX),
        };

        for (size_t index = 0U; index < sizeof(counters) / sizeof(counters[0]);
             ++index) {
            check(commit(access, first_vthread, counters[index]) ==
                      RUNTIMEC_STATUS_SUCCESS,
                  "a commit onto a shaped slot must succeed");
            check(slot_is_canonical(handle, first_key, counters[index]),
                  "a commit onto a shaped slot must leave the canonical wire");
            check(read_back_equals(access, first_vthread, counters[index]),
                  "a commit onto a shaped slot must read back unchanged");
            check(slot_offset(handle, first_key) == offset_before,
                  "a commit onto a shaped slot must not move the value");
        }
    }

    /* 3. 反向对照：形状不符的槽必须被修回规范 wire。每种槽只差一项。 */
    {
        const runtimec_program_counter_t counter = make_counter(2, 5);
        const uint64_t canonical_attr_size = slot_attr_size(handle, first_key);
        const struct {
            test_shape_t shape;
            bool same_attr_size; /* attr 区长度是否与规范形状相同 */
            const char *message;
        } cases[] = {
            {{4U, {{KVLANG_XVALUE_ATTR_TAG_LANGTYPE, TEST_COUNTER_LANGTYPE},
                   {0U, NULL}}},
             true, "a slot with a narrower body must be rewritten whole"},
            {{16U, {{KVLANG_XVALUE_ATTR_TAG_LANGTYPE, TEST_COUNTER_LANGTYPE},
                    {0U, NULL}}},
             true, "a slot with a wider body must be rewritten whole"},
            {{TEST_COUNTER_BODY_SIZE,
              {{KVLANG_XVALUE_ATTR_TAG_LANGTYPE, "[2]int64"}, {0U, NULL}}},
             true,
             "a slot with another langtype of the same length must be "
             "rewritten whole"},
            {{TEST_COUNTER_BODY_SIZE, {{0U, NULL}, {0U, NULL}}}, false,
             "a slot without a langtype must be rewritten whole"},
            {{TEST_COUNTER_BODY_SIZE,
              {{KVLANG_XVALUE_ATTR_TAG_LANGTYPE, TEST_COUNTER_LANGTYPE},
               {TEST_OTHER_ATTR_TAG, "xyz"}}},
             false,
             "a slot with an extra attr record must be rewritten whole"},
        };

        for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]);
             ++index) {
            /* 前置：槽确实是想要的那个形状——否则下面是在测别的东西。 */
            check(write_shape(handle, first_key, &cases[index].shape) &&
                      !slot_is_canonical(handle, first_key, counter) &&
                      (slot_attr_size(handle, first_key) ==
                       canonical_attr_size) == cases[index].same_attr_size,
                  "setup: the slot must hold the intended non-canonical shape");
            check(commit_repairs(access, handle, first_vthread, first_key,
                                 counter),
                  cases[index].message);
        }

        /*
         * langtype 长度单独一种，要两次写才摆得出来：
         *   先写 attr = [空记录][langtype `[2]int32`]（14 字节）；
         *   再原地写 attr = [空记录][langtype `[2]in`]（11 字节，与规范等长）。
         * 第二次是容量内原地，attr 区之后还留着上一次的 `t32`。于是记录说
         * langtype 是 5 个字符，而数据起点往后 8 个字节仍拼得出 `[2]int32`——
         * 只比内容、不比长度的判据会把它认成规范形状。
         */
        {
            const test_shape_t longer = {
                TEST_COUNTER_BODY_SIZE,
                {{TEST_OTHER_ATTR_TAG, ""},
                 {KVLANG_XVALUE_ATTR_TAG_LANGTYPE, TEST_COUNTER_LANGTYPE}}};
            const test_shape_t shorter = {
                TEST_COUNTER_BODY_SIZE,
                {{TEST_OTHER_ATTR_TAG, ""},
                 {KVLANG_XVALUE_ATTR_TAG_LANGTYPE, "[2]in"}}};

            check(write_shape(handle, first_key, &longer) &&
                      write_shape(handle, first_key, &shorter) &&
                      slot_attr_size(handle, first_key) ==
                          canonical_attr_size &&
                      slot_has_short_langtype_with_stale_tail(handle,
                                                              first_key),
                  "setup: the slot must hold a short langtype followed by a "
                  "stale tail");
            check(commit_repairs(access, handle, first_vthread, first_key,
                                 counter),
                  "a slot whose langtype is shorter than its bytes suggest "
                  "must be rewritten whole");
        }
    }

    /* 4. 负 ordinal 被拒，槽不动。 */
    {
        const runtimec_program_counter_t kept = make_counter(2, 5);

        check(commit(access, first_vthread, make_counter(2, -1)) ==
                  RUNTIMEC_STATUS_INVALID,
              "a negative ordinal must be rejected");
        check(slot_is_canonical(handle, first_key, kept),
              "a rejected commit must leave the slot untouched");
    }

    /* 5. 两个 vthread 各写各的。 */
    {
        const runtimec_program_counter_t first = make_counter(3, 30);
        const runtimec_program_counter_t second = make_counter(4, 40);

        check(commit(access, second_vthread, second) ==
                  RUNTIMEC_STATUS_SUCCESS,
              "the commit for another vthread must succeed");
        check(commit(access, first_vthread, first) == RUNTIMEC_STATUS_SUCCESS,
              "the commit for the first vthread must still succeed");
        check(slot_is_canonical(handle, second_key, second),
              "a commit must not change another vthread's counter");
        check(slot_is_canonical(handle, first_key, first),
              "each vthread must keep its own counter");
    }

    runtimec_error_reset(&error);
    check(runtimec_kvspace_access_destroy(access, &error) ==
              RUNTIMEC_STATUS_SUCCESS,
          "the kvspace access must destroy cleanly");
    kvspaceClose(handle);
    remove_store(directory);

    if (g_failures != 0) {
        printf("program_counter_commit: FAIL (%d failure(s))\n", g_failures);
        return 1;
    }
    printf("program_counter_commit: PASS\n");
    return 0;
}
