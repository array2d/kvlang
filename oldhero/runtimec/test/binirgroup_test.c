#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kvspace/kvspace.h>
#include <kvspace/kvspace_xvalue.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <kvlang/binir.h>

#include "binir/print.h"

#define BINIRGROUP_OUTPUT_KEY "/lib/test/iops.bin"

#define BINIR_OPID_ADD_INT64 37U
#define BINIR_OPID_LE_INT64 1005U
#define BINIR_OPID_MEMCPY 1810U
#define BINIR_OPID_RETURN 1817U
#define BINIR_OPID_GOTO 1818U
#define BINIR_OPID_BRANCH 1819U

#define PLACEHOLDER_I 0xB1U
#define PLACEHOLDER_N 0xB2U
#define PLACEHOLDER_ONE 0xB3U
#define PLACEHOLDER_A 0xB4U
#define PLACEHOLDER_TMP 0xB5U
#define PLACEHOLDER_EIGHT 0xB6U
#define PLACEHOLDER_COND 0xB7U

enum { ENTRY_CELL = 0 };

static const binir_t FIXTURE[] = {
    {.opcode = BINIR_OPID_LE_INT64, .payload_count = 3, .kvpc_adder = 1},
    {.opcode = PLACEHOLDER_I},
    {.opcode = PLACEHOLDER_N},
    {.opcode = PLACEHOLDER_COND},
    {.opcode = BINIR_OPID_BRANCH, .payload_count = 3, .kvpc_adder = 1},
    {.opcode = PLACEHOLDER_COND},
    {.opcode = 8U},
    {.opcode = 20U},
    {.opcode = BINIR_OPID_ADD_INT64, .payload_count = 3, .kvpc_adder = 1},
    {.opcode = PLACEHOLDER_A},
    {.opcode = PLACEHOLDER_ONE},
    {.opcode = PLACEHOLDER_TMP},
    {.opcode = BINIR_OPID_MEMCPY, .payload_count = 3, .kvpc_adder = 1},
    {.opcode = PLACEHOLDER_TMP},
    {.opcode = PLACEHOLDER_EIGHT},
    {.opcode = PLACEHOLDER_A},
    {.opcode = BINIR_OPID_ADD_INT64, .payload_count = 3, .kvpc_adder = 1},
    {.opcode = PLACEHOLDER_I},
    {.opcode = PLACEHOLDER_ONE},
    {.opcode = PLACEHOLDER_I},
    {.opcode = BINIR_OPID_RETURN, .payload_count = 0, .kvpc_adder = 1},
};

static void require(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

int main(int argc, char **argv) {
    require(argc == 2, "usage: binirgroup_test <dsn>");
    void *kvspace = kvspaceConnect(argv[1]);
    if (kvspace == NULL) {
        fprintf(stderr, "FAIL: cannot connect %s\n", argv[1]);
        return 1;
    }

    const uint64_t body_length =
        (uint64_t)(sizeof(FIXTURE) / sizeof(FIXTURE[0])) * BINIR_CELL_SIZE;
    char langtype[32];
    const int langtype_length =
        snprintf(langtype, sizeof(langtype), "[%llu]uint8",
                 (unsigned long long)body_length);
    require(langtype_length > 0 &&
                (size_t)langtype_length < sizeof(langtype),
            "langtype text does not fit");

    const uint16_t attr_length =
        (uint16_t)(3U + (uint16_t)langtype_length);
    uint64_t value_offset = 0U;
    const int status = kvspaceRealloc(kvspace, BINIRGROUP_OUTPUT_KEY, NULL,
                                      body_length, attr_length, &value_offset);
    if (status != KVSPACE_OK) {
        fprintf(stderr, "FAIL: cannot write %s: %s\n",
                BINIRGROUP_OUTPUT_KEY, strerror(-status));
        kvspaceClose(kvspace);
        return 1;
    }
    uint8_t *base = kvspaceXvalueInProcessAddress(kvspace);
    require(base != NULL, "kvspace has no process address");
    uint8_t *body = base + value_offset + KVSPACE_XVALUE_HEAD_LEN;
    require(((uintptr_t)body & (BINIR_CELL_SIZE - 1U)) == 0U,
            "body must be 8-byte aligned");
    memcpy(body, FIXTURE, (size_t)body_length);

    uint8_t *attr = body + body_length;
    attr[0] = (uint8_t)KVLANG_XVALUE_ATTR_TAG_LANGTYPE;
    attr[1] = (uint8_t)(langtype_length & 0xFF);
    attr[2] = (uint8_t)((langtype_length >> 8) & 0xFF);
    memcpy(attr + 3, langtype, (size_t)langtype_length);

    printf("wrote %s: cells=%zu bytes=%llu langtype=%s\n",
           BINIRGROUP_OUTPUT_KEY,
           sizeof(FIXTURE) / sizeof(FIXTURE[0]),
           (unsigned long long)body_length, langtype);
    const binir_group_t written = {
        .cells = (const binir_t *)(const void *)body,
        .cell_count = (uint32_t)(sizeof(FIXTURE) / sizeof(FIXTURE[0])),
        .entry_cell = (uint32_t)ENTRY_CELL,
    };
    binir_group_print(stdout, &written);
    kvspaceClose(kvspace);
    return 0;
}
