/*
 * 帧槽地址由**持有它的帧**在窗口入口复核，不进适配器的地址账本。
 *
 * 被测的三处：
 *   - `runtimec_kvspace_access_recheck_frame_xvalue_address`（适配器：问一条）；
 *   - `runtimec_frame_state_recheck_addresses`（帧状态表：问自己那张绑定表）；
 *   - `runtimec_kvspace_access_resolve_frame_xvalue_address` 不再登记账本。
 *
 * 判据（每条都能独立失败；末尾注明删掉哪段实现它会变红）：
 *   1. 帧不在表里 → 复核成功，generation 不动。
 *   2. 帧带着绑定、存储没动 → generation 不动，绑定原样，`open` 判 REUSED。
 *   3. **范围**：别的帧持有的 key 被搬移，复核本帧时 generation 不动、本帧绑定
 *      原样。——复核若扫到别的帧，这一条变红。
 *   4. 本帧持有的 key 被搬移 → generation **恰好前进 1**，绑定表被清空，`open`
 *      判 REBUILT。——适配器不推进 generation，或表不清空，这一条变红。
 *   5. **只发现一次**：对同一帧再复核一遍，generation 不再前进。——表不清空，
 *      这一条变红（同一个失效地址被发现两次）。
 *   6. 本帧持有的 key 被删除 → 与搬移同一个结论。
 *   7. 内联绑定、未绑定的槽、不属于这一代的条目都不复核。——循环若不跳过内联
 *      绑定，会拿零地址去问适配器并失败；若不按 generation 取条目，会为一条
 *      执行期根本读不到的绑定推进 generation。
 *   8. **帧槽不进账本**：解析 2000 个不同的帧槽全部成功（账本上限是 1024 槽、
 *      装载 3/4，登记的话第 769 个就失败）；解析过、但没人持有的帧槽被搬移，
 *      `source_revision` 的 generation 不动。——帧解析若仍登记，这两条变红。
 *   9. **静态地址仍由账本复核**（正向对照）：解析过的静态 key 被搬移，
 *      `source_revision` 的 generation 恰好前进 1，再问一次不再前进。——没有
 *      这一条，「账本干脆什么都不记」也能让第 8 条通过。
 *  10. 适配器入口拒绝它不该接的请求：静态 key、零地址。
 *
 * 搬移用存储自己的写原语做（`kvspaceRealloc` 放大到超出原 box），每次都先断言
 * 偏移确实变了——偏移没变的话，后面测的就不是「搬移」。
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
#include <kvspace/kvspace.h>

#include "binrwir/frame_bindings.h"
#include "contract/allocator.h"
#include "contract/error.h"
#include "contract/kvspace_access.h"
#include "contract/kvspace_interface.h"
#include "contract/snapshot.h"
#include "contract/view.h"
#include "engine/frame_state.h"

#define TEST_FUNCTION_PATH "/lib/test"
/* 账本上限 1024 槽、装载 3/4：登记到第 769 条就满。取一个明显越过它的数。 */
#define TEST_FRAME_KEY_COUNT 2000U
#define TEST_SLOT_CAPACITY 4U
#define TEST_SMALL_BODY_SIZE 8U
/* 远大于任何小 box 的容量：放大到这个尺寸一定换 box。 */
#define TEST_LARGE_BODY_SIZE 4096U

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

static runtimec_key_view_t key_view(const char *text) {
    return runtimec_key_view_make(text, strlen(text));
}

/* 建一个 8 字节 body、无 attr 的值。 */
static bool create_value(void *handle, const char *key) {
    uint64_t value_offset = 0U;
    char message[128];

    return kvspaceRealloc(handle, key, TEST_SMALL_BODY_SIZE, 0U, &value_offset,
                          message, (uint32_t)sizeof(message)) == 0;
}

static uint64_t value_offset_of(void *handle, const char *key) {
    uint64_t value_offset = UINT64_MAX;
    char message[128];

    if (kvspaceResolveOffset(handle, key, 0U, &value_offset, message,
                             (uint32_t)sizeof(message)) != 0) {
        return UINT64_MAX;
    }
    return value_offset;
}

/* 把一个已存在的值搬到别的 box；返回偏移是否真的变了。 */
static bool relocate_value(void *handle, const char *key) {
    const uint64_t offset_before = value_offset_of(handle, key);
    uint64_t value_offset = 0U;
    char message[128];

    if (offset_before == UINT64_MAX ||
        kvspaceRealloc(handle, key, TEST_LARGE_BODY_SIZE, 0U, &value_offset,
                       message, (uint32_t)sizeof(message)) != 0) {
        return false;
    }
    return value_offset_of(handle, key) != offset_before;
}

static bool remove_value(void *handle, const char *key) {
    char message[128];

    return kvspaceFree(handle, key, message, (uint32_t)sizeof(message)) == 0 &&
           value_offset_of(handle, key) == UINT64_MAX;
}

/* 帧目录与 `‥lib` 就位——`frame_generation` 读的就是那枚系统键。 */
static bool establish_frame(runtimec_kvspace_access_t *access,
                            const runtimec_snapshot_t *snapshot,
                            const char *frame_path) {
    runtimec_error_t error;

    runtimec_error_reset(&error);
    return runtimec_kvspace_access_ensure_frame(
               access, snapshot, key_view(frame_path),
               runtimec_string_view_from_c_string(TEST_FUNCTION_PATH),
               &error) == RUNTIMEC_STATUS_SUCCESS;
}

/* 适配器当前的 generation；取不到返回 0（0 不是合法的 generation）。 */
static uint64_t current_generation(runtimec_kvspace_access_t *access,
                                   const runtimec_snapshot_t *snapshot,
                                   const char *frame_path) {
    uint64_t generation = 0U;
    runtimec_error_t error;

    runtimec_error_reset(&error);
    if (runtimec_kvspace_access_frame_generation(
            access, snapshot, key_view(frame_path), &generation, &error) !=
        RUNTIMEC_STATUS_SUCCESS) {
        return 0U;
    }
    return generation;
}

/* 按窗口的做法绑一个槽：现解析地址，记进这一帧的绑定表。 */
static bool bind_slot(runtimec_kvspace_access_t *access,
                      const runtimec_snapshot_t *snapshot,
                      runtimec_frame_state_t *state, uint16_t slot,
                      const char *key, uint64_t binding_generation) {
    runtimec_xvalue_address_t address = RUNTIMEC_XVALUE_ADDRESS_NONE;
    uint64_t generation = 0U;
    runtimec_error_t error;

    runtimec_error_reset(&error);
    if (runtimec_kvspace_access_resolve_frame_xvalue_address(
            access, snapshot, key_view(key), &address, &generation, &error) !=
            RUNTIMEC_STATUS_SUCCESS ||
        address == RUNTIMEC_XVALUE_ADDRESS_NONE) {
        return false;
    }
    return binrwir_frame_bindings_bind(state->bindings, slot, key_view(key),
                                       key_view(key), address,
                                       binding_generation) ==
           RUNTIMEC_STATUS_SUCCESS;
}

/* 这一帧的这个槽，执行期此刻读不读得到。 */
static bool slot_is_bound(const runtimec_frame_state_t *state, uint16_t slot) {
    const binrwir_frame_binding_t *binding = NULL;

    return binrwir_frame_bindings_get(state->bindings, slot, state->generation,
                                      &binding) == RUNTIMEC_STATUS_SUCCESS &&
           binding != NULL;
}

static runtimec_status_t recheck(runtimec_frame_state_table_t *table,
                                 runtimec_kvspace_access_t *access,
                                 const char *frame_path) {
    runtimec_error_t error;

    runtimec_error_reset(&error);
    return runtimec_frame_state_recheck_addresses(table, access,
                                                  key_view(frame_path), &error);
}

/* 打开一帧并回报三态；失败返回 INVALID。 */
static runtimec_frame_state_result_t open_frame(
    runtimec_frame_state_table_t *table, runtimec_kvspace_access_t *access,
    const runtimec_snapshot_t *snapshot, const char *frame_path,
    runtimec_frame_state_t **output_state) {
    runtimec_frame_state_result_t result = RUNTIMEC_FRAME_STATE_INVALID;
    runtimec_error_t error;

    runtimec_error_reset(&error);
    *output_state = NULL;
    if (runtimec_frame_state_open(
            table, key_view(frame_path),
            runtimec_string_view_from_c_string(TEST_FUNCTION_PATH),
            current_generation(access, snapshot, frame_path),
            TEST_SLOT_CAPACITY, output_state, &result, &error) !=
        RUNTIMEC_STATUS_SUCCESS) {
        return RUNTIMEC_FRAME_STATE_INVALID;
    }
    return result;
}

/* 写 `/lib/test/‥ctime`：`source_revision` 要求函数有可读的 int64 源代次。 */
static bool write_source_generation(void *handle) {
    static const uint8_t body[8] = {1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    uint8_t *wire = NULL;
    uint64_t wire_size = 0U;
    char message[128];
    bool wrote = false;

    if (kvlangXvalueHeadNewSlack(body, sizeof(body), "int64", &wire,
                                 &wire_size) != 0 ||
        wire == NULL || wire_size > UINT32_MAX) {
        return false;
    }
    wrote = runtimec_kvspace_write_wire(handle, TEST_FUNCTION_PATH "/‥ctime",
                                        wire, (uint32_t)wire_size, message,
                                        (uint32_t)sizeof(message));
    free(wire);
    return wrote;
}

/* `source_revision` 给出的 generation；失败返回 0。 */
static uint64_t revision_generation(runtimec_kvspace_access_t *access) {
    runtimec_source_revision_t revision;
    runtimec_error_t error;

    runtimec_error_reset(&error);
    if (runtimec_kvspace_access_source_revision(
            access, key_view(TEST_FUNCTION_PATH), &revision, &error) !=
        RUNTIMEC_STATUS_SUCCESS) {
        return 0U;
    }
    return revision.generation;
}

static void remove_store(const char *directory) {
    static const char *const files[] = {"store.shm", "store.shm.gen",
                                        "store.shm.garb", "store.shm.sbo.data",
                                        "store.shm.sbo.head"};
    char path[512];

    for (size_t ordinal = 0U; ordinal < sizeof(files) / sizeof(files[0]);
         ++ordinal) {
        snprintf(path, sizeof(path), "%s/%s", directory, files[ordinal]);
        (void)remove(path);
    }
    (void)rmdir(directory);
}

int main(void) {
    static const char first_frame[] = "/vthread/9/[1]";
    static const char second_frame[] = "/vthread/9/[2]";
    static const char third_frame[] = "/vthread/9/[3]";
    static const char fourth_frame[] = "/vthread/9/[4]";
    static const char absent_frame[] = "/vthread/9/[5]";
    static const char first_key[] = "/vthread/9/[1]/x";
    static const char first_other_key[] = "/vthread/9/[1]/y";
    static const char second_key[] = "/vthread/9/[2]/z";
    static const char third_key[] = "/vthread/9/[3]/w";
    static const char fourth_key[] = "/vthread/9/[4]/v";
    static const char fourth_older_key[] = "/vthread/9/[4]/u";
    static const char unheld_key[] = "/vthread/9/[1]/q";
    static const char static_key[] = "/data/k";
    static const uint8_t inline_bytes[4] = {1U, 2U, 3U, 4U};
    char directory[128];
    char data_source[256];
    void *handle = NULL;
    runtimec_kvspace_access_t *access = NULL;
    runtimec_kvspace_access_request_t request;
    runtimec_frame_state_table_t table;
    runtimec_snapshot_t snapshot;
    runtimec_error_t error;
    runtimec_frame_state_t *first_state = NULL;
    runtimec_frame_state_t *second_state = NULL;
    runtimec_frame_state_t *third_state = NULL;
    runtimec_frame_state_t *fourth_state = NULL;
    uint64_t generation = 0U;

    /* 每次运行一套自己的 store：固定路径会撞上别的运行或旧布局留下的文件。 */
    snprintf(directory, sizeof(directory),
             "/tmp/runtimec-frame-recheck-test-%d", (int)getpid());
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
    runtimec_frame_state_table_initialize(&table, request.allocator);
    runtimec_snapshot_reset(&snapshot);

    check(establish_frame(access, &snapshot, first_frame) &&
              establish_frame(access, &snapshot, second_frame) &&
              establish_frame(access, &snapshot, third_frame) &&
              establish_frame(access, &snapshot, fourth_frame) &&
              create_value(handle, first_key) &&
              create_value(handle, first_other_key) &&
              create_value(handle, second_key) &&
              create_value(handle, third_key) &&
              create_value(handle, fourth_key) &&
              create_value(handle, fourth_older_key) &&
              create_value(handle, unheld_key) &&
              create_value(handle, static_key) &&
              write_source_generation(handle),
          "setup: frames and values must be created");
    generation = current_generation(access, &snapshot, first_frame);
    check(generation != 0U, "setup: the adapter must report a generation");

    /* 1. 帧不在表里。 */
    check(recheck(&table, access, absent_frame) == RUNTIMEC_STATUS_SUCCESS,
          "rechecking a frame that is not in the table must succeed");
    check(current_generation(access, &snapshot, first_frame) == generation,
          "rechecking a frame that is not in the table must not advance the "
          "generation");

    /* 2. 带着绑定、存储没动。 */
    check(open_frame(&table, access, &snapshot, first_frame, &first_state) ==
                  RUNTIMEC_FRAME_STATE_CREATED &&
              first_state != NULL &&
              bind_slot(access, &snapshot, first_state, 0U, first_key,
                        first_state->generation) &&
              bind_slot(access, &snapshot, first_state, 1U, first_other_key,
                        first_state->generation),
          "setup: the first frame must be created and bound");
    check(recheck(&table, access, first_frame) == RUNTIMEC_STATUS_SUCCESS,
          "rechecking unchanged addresses must succeed");
    check(current_generation(access, &snapshot, first_frame) == generation,
          "rechecking unchanged addresses must not advance the generation");
    check(slot_is_bound(first_state, 0U) && slot_is_bound(first_state, 1U),
          "rechecking unchanged addresses must keep the bindings");
    check(open_frame(&table, access, &snapshot, first_frame, &first_state) ==
              RUNTIMEC_FRAME_STATE_REUSED,
          "a frame whose addresses are unchanged must be reused");

    /* 3. 范围：别的帧持有的 key 被搬移，不影响本帧的复核。 */
    check(open_frame(&table, access, &snapshot, second_frame, &second_state) ==
                  RUNTIMEC_FRAME_STATE_CREATED &&
              second_state != NULL &&
              bind_slot(access, &snapshot, second_state, 0U, second_key,
                        second_state->generation),
          "setup: the second frame must be created and bound");
    check(relocate_value(handle, second_key),
          "setup: the second frame's value must really move");
    check(recheck(&table, access, first_frame) == RUNTIMEC_STATUS_SUCCESS,
          "rechecking a frame must succeed while another frame is stale");
    check(current_generation(access, &snapshot, first_frame) == generation,
          "an address held by another frame must not advance the generation "
          "when this frame is rechecked");
    check(slot_is_bound(first_state, 0U) && slot_is_bound(first_state, 1U),
          "an address held by another frame must not clear this frame's "
          "bindings");

    /* 4. 本帧持有的 key 被搬移。 */
    check(recheck(&table, access, second_frame) == RUNTIMEC_STATUS_SUCCESS,
          "rechecking a frame with a moved value must succeed");
    check(current_generation(access, &snapshot, second_frame) ==
              generation + 1U,
          "a moved value must advance the generation exactly once");
    check(!slot_is_bound(second_state, 0U),
          "a moved value must clear the frame's bindings");

    /* 5. 只发现一次。 */
    check(recheck(&table, access, second_frame) == RUNTIMEC_STATUS_SUCCESS,
          "rechecking a cleared frame must succeed");
    check(current_generation(access, &snapshot, second_frame) ==
              generation + 1U,
          "a stale address must be found once, not on every recheck");
    check(open_frame(&table, access, &snapshot, second_frame, &second_state) ==
              RUNTIMEC_FRAME_STATE_REBUILT,
          "a frame whose address moved must be rebuilt");
    generation += 1U;

    /* 6. 本帧持有的 key 被删除。 */
    check(open_frame(&table, access, &snapshot, third_frame, &third_state) ==
                  RUNTIMEC_FRAME_STATE_CREATED &&
              third_state != NULL &&
              bind_slot(access, &snapshot, third_state, 0U, third_key,
                        third_state->generation),
          "setup: the third frame must be created and bound");
    check(remove_value(handle, third_key),
          "setup: the third frame's value must really be removed");
    check(recheck(&table, access, third_frame) == RUNTIMEC_STATUS_SUCCESS,
          "rechecking a frame with a removed value must succeed");
    check(current_generation(access, &snapshot, third_frame) ==
              generation + 1U,
          "a removed value must advance the generation exactly once");
    check(!slot_is_bound(third_state, 0U),
          "a removed value must clear the frame's bindings");
    generation += 1U;

    /* 7. 内联绑定、未绑定的槽、不属于这一代的条目都不复核。 */
    check(open_frame(&table, access, &snapshot, fourth_frame, &fourth_state) ==
                  RUNTIMEC_FRAME_STATE_CREATED &&
              fourth_state != NULL &&
              binrwir_frame_bindings_bind_inline(
                  fourth_state->bindings, 0U, key_view(fourth_frame),
                  runtimec_bytes_view_make(inline_bytes, sizeof(inline_bytes)),
                  fourth_state->generation) == RUNTIMEC_STATUS_SUCCESS &&
              bind_slot(access, &snapshot, fourth_state, 2U, fourth_key,
                        fourth_state->generation) &&
              bind_slot(access, &snapshot, fourth_state, 3U, fourth_older_key,
                        fourth_state->generation + 1U),
          "setup: the fourth frame must hold an inline binding, a bound slot "
          "and an entry of another generation");
    check(!slot_is_bound(fourth_state, 3U),
          "setup: an entry of another generation must be unreadable at "
          "execution time");
    check(relocate_value(handle, fourth_older_key),
          "setup: the value behind the other-generation entry must really "
          "move");
    check(recheck(&table, access, fourth_frame) == RUNTIMEC_STATUS_SUCCESS,
          "a frame with inline and unbound slots must recheck cleanly");
    check(current_generation(access, &snapshot, fourth_frame) == generation,
          "only bindings readable at execution time may advance the "
          "generation");
    check(slot_is_bound(fourth_state, 0U) && slot_is_bound(fourth_state, 2U),
          "a clean recheck must keep the inline and the bound slot");

    /* 8. 帧槽不进账本。 */
    {
        bool resolved_all = true;

        for (uint32_t ordinal = 0U; ordinal < TEST_FRAME_KEY_COUNT; ++ordinal) {
            char key[64];
            runtimec_xvalue_address_t address = RUNTIMEC_XVALUE_ADDRESS_NONE;
            uint64_t resolved_generation = 0U;

            snprintf(key, sizeof(key), "/vthread/9/[1]/m%u", (unsigned)ordinal);
            runtimec_error_reset(&error);
            if (!create_value(handle, key) ||
                runtimec_kvspace_access_resolve_frame_xvalue_address(
                    access, &snapshot, key_view(key), &address,
                    &resolved_generation, &error) != RUNTIMEC_STATUS_SUCCESS) {
                resolved_all = false;
                break;
            }
        }
        check(resolved_all,
              "resolving many distinct frame slots must not exhaust the "
              "address ledger");
    }
    {
        runtimec_xvalue_address_t address = RUNTIMEC_XVALUE_ADDRESS_NONE;
        uint64_t resolved_generation = 0U;
        const uint64_t before = revision_generation(access);

        runtimec_error_reset(&error);
        check(before != 0U &&
                  runtimec_kvspace_access_resolve_frame_xvalue_address(
                      access, &snapshot, key_view(unheld_key), &address,
                      &resolved_generation, &error) ==
                      RUNTIMEC_STATUS_SUCCESS &&
                  relocate_value(handle, unheld_key),
              "setup: a resolved frame slot that nobody holds must really "
              "move");
        check(revision_generation(access) == before,
              "a moved frame slot that nobody holds must not advance the "
              "source revision");
    }

    /* 9. 静态地址仍由账本复核。 */
    {
        runtimec_xvalue_address_t address = RUNTIMEC_XVALUE_ADDRESS_NONE;
        const uint64_t before = revision_generation(access);

        runtimec_error_reset(&error);
        check(before != 0U &&
                  runtimec_kvspace_access_resolve_static_xvalue_address(
                      access, &snapshot, key_view(static_key), &address,
                      &error) == RUNTIMEC_STATUS_SUCCESS &&
                  address != RUNTIMEC_XVALUE_ADDRESS_NONE &&
                  revision_generation(access) == before &&
                  relocate_value(handle, static_key),
              "setup: a resolved static value must really move");
        check(revision_generation(access) == before + 1U,
              "a moved static value must advance the source revision exactly "
              "once");
        check(revision_generation(access) == before + 1U,
              "the source revision must be the same when asked again");
    }

    /* 10. 适配器入口拒绝它不该接的请求。 */
    {
        bool current = true;
        const uint64_t before = current_generation(access, &snapshot,
                                                   first_frame);

        runtimec_error_reset(&error);
        check(runtimec_kvspace_access_recheck_frame_xvalue_address(
                  access, key_view(static_key), UINT64_C(4096), &current,
                  &error) == RUNTIMEC_STATUS_UNSUPPORTED &&
                  !current,
              "a static key must be refused by the frame address recheck");
        current = true;
        runtimec_error_reset(&error);
        check(runtimec_kvspace_access_recheck_frame_xvalue_address(
                  access, key_view(first_key), RUNTIMEC_XVALUE_ADDRESS_NONE,
                  &current, &error) == RUNTIMEC_STATUS_INVALID &&
                  !current,
              "a null held address must be refused");
        check(current_generation(access, &snapshot, first_frame) == before,
              "a refused recheck must not advance the generation");
    }

    runtimec_frame_state_table_release(&table);
    runtimec_error_reset(&error);
    check(runtimec_kvspace_access_destroy(access, &error) ==
              RUNTIMEC_STATUS_SUCCESS,
          "the kvspace access must destroy cleanly");
    kvspaceClose(handle);
    remove_store(directory);

    if (g_failures != 0) {
        printf("frame_address_recheck: FAIL (%d failure(s))\n", g_failures);
        return 1;
    }
    printf("frame_address_recheck: PASS\n");
    return 0;
}
