#ifndef BINIR_PRINT_H
#define BINIR_PRINT_H


#include <stdio.h>

#include <kvlang/binir.h>

#ifdef __cplusplus
extern "C" {
#endif

void binir_print(FILE *stream, uint32_t index, binir_t cell);

void binir_print_operand(FILE *stream, uint32_t index,
                           binir_operand_t operand);

void binir_group_print(FILE *stream, const binir_group_t *group);

#ifdef __cplusplus
}
#endif

#endif
