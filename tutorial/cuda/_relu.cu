// def cuda/_relu(float64 #value) -> (float64 #result)
#include <stdint.h>

extern "C" __global__ void _relu(const double *reads, double *writes, uint64_t rows) {
    const uint64_t row = (uint64_t)blockIdx.x * blockDim.x + threadIdx.x;
    if (row < rows)
        writes[row] = reads[row] > 0.0 ? reads[row] : 0.0;
}
