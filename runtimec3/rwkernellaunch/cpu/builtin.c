#include "launch.h"
#include "rwkernel_slot.h"
#include <math.h>

typedef union { uint64_t bits; double number; } Scalar;

#include "rwkernel_entries.h"

const RWKernel *rwkernel_builtin(const char *name) {
    for (size_t index = 0; index < sizeof builtins / sizeof builtins[0]; ++index)
        if (!strcmp(builtins[index].name, name)) return &builtins[index];
    return NULL;
}

int rwkernel_execute_builtin(const RWKernel *kernel, const uint64_t *reads, uint64_t *writes, size_t rows, uint8_t *types) {
    const uint16_t read_count = kernel->read_count;
    if (kernel->dispatch) {
        if (!types)
            return -EINVAL;
        if (kernel->dispatch == entry_div && types[0] == RWKERNEL_INT64 && types[1] == RWKERNEL_INT64 && !reads[1])
            return -EDOM;
        RWKernelArgument result = kernel->dispatch(reads, types);
        if (!rwkernel_accepts(kernel->signature[read_count], result.type, result.bits))
            return -EINVAL;
        types[read_count] = result.type;
        writes[0] = result.bits;
        return 0;
    }
    Entry entry = kernel->entry;
    if (entry == entry_mod)
        for (size_t row = 0; row < rows; ++row)
            if (!reads[row * read_count + 1])
                return -EDOM;
    for (size_t row = 0; row < rows; ++row) {
        int status = entry(reads + row * read_count, writes + row);
        if (status) return status;
    }
    return 0;
}
