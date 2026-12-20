#ifndef BINIR_HANDLER_H
#define BINIR_HANDLER_H


#include <stdint.h>

#include <kvlang/binir.h>

#ifdef __cplusplus
extern "C" {
#endif

struct runtimec_runtime;

typedef struct binir_instruction {
    uint16_t opcode;
    uint16_t kvpc_adder;
    uint32_t payload_count;
    const binir_operand_t *payloads;
} binir_instruction_t;

typedef void (*binir_handler_t)(struct runtimec_runtime *runtime,
                                  const binir_instruction_t *instruction);

extern const binir_handler_t binir_handler_table[];
extern const uint32_t binir_handler_count;

void runtimec_binir_arithmetic_execute(struct runtimec_runtime *runtime,
                                         const binir_instruction_t *instruction);
void runtimec_binir_unary_execute(struct runtimec_runtime *runtime,
                                    const binir_instruction_t *instruction);
void runtimec_binir_integer_execute(struct runtimec_runtime *runtime,
                                      const binir_instruction_t *instruction);
void runtimec_binir_equality_execute(struct runtimec_runtime *runtime,
                                       const binir_instruction_t *instruction);
void runtimec_binir_order_execute(struct runtimec_runtime *runtime,
                                    const binir_instruction_t *instruction);
void runtimec_binir_logic_execute(struct runtimec_runtime *runtime,
                                    const binir_instruction_t *instruction);
void runtimec_binir_cast_execute(struct runtimec_runtime *runtime,
                                   const binir_instruction_t *instruction);
void runtimec_binir_memory_execute(struct runtimec_runtime *runtime,
                                     const binir_instruction_t *instruction);
void runtimec_binir_control_execute(struct runtimec_runtime *runtime,
                                      const binir_instruction_t *instruction);
void runtimec_binir_string_execute(struct runtimec_runtime *runtime,
                                     const binir_instruction_t *instruction);
void runtimec_binir_storage_execute(struct runtimec_runtime *runtime,
                                      const binir_instruction_t *instruction);
void runtimec_binir_key_execute(struct runtimec_runtime *runtime,
                                  const binir_instruction_t *instruction);
void runtimec_binir_time_execute(struct runtimec_runtime *runtime,
                                   const binir_instruction_t *instruction);
void runtimec_binir_bool_execute(struct runtimec_runtime *runtime,
                                   const binir_instruction_t *instruction);

#ifdef __cplusplus
}
#endif

#endif
