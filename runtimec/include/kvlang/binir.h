#ifndef BINIR_BINIR_H
#define BINIR_BINIR_H


#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BINIR_CELL_SIZE 8U

#define BINIR_OPCODE_FOREIGN UINT16_C(0x0FFF)

typedef struct binir {
    uint64_t opcode : 16;
    uint64_t payload_count : 24;
    uint64_t kvpc_adder : 16;
    uint64_t reserved : 8;
} binir_t;

_Static_assert(sizeof(binir_t) == BINIR_CELL_SIZE,
               "binir cells are exactly 8 bytes");

typedef struct binir_group {
    const binir_t *cells;
    uint32_t cell_count;
    uint32_t entry_cell;
} binir_group_t;

_Static_assert(sizeof(binir_group_t) % BINIR_CELL_SIZE == 0,
               "binir groups stay 8-byte sized");

typedef uint64_t binir_operand_t;

_Static_assert(sizeof(binir_operand_t) == BINIR_CELL_SIZE,
               "binir operands are exactly 8 bytes");

#ifdef __cplusplus
}
#endif

#endif
