#include <stdlib.h>

#include "binir/handler.h"

void runtimec_binir_storage_execute(struct runtimec_runtime *runtime,
                                      const binir_instruction_t *instruction) {
    (void)runtime;
    (void)instruction;
    abort();
}
