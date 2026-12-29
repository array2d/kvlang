// def cuda/_add(int64 #left, int64 #right) -> (int64 #result) on gpu/nvidia
#include <stdint.h>

extern "C" __global__ void _add(const uint64_t *reads, uint64_t *writes, uint64_t rows) {
    const uint64_t row = (uint64_t)blockIdx.x * blockDim.x + threadIdx.x;
    if (row < rows)
        writes[row] = reads[2 * row] + reads[2 * row + 1];
}
