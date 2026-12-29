// def cuda/_relu() -> (inplace [+]float64 #values) on gpu/nvidia
#include <stdint.h>

extern "C" __global__ void _relu(double *values, uint64_t elements) {
    const uint64_t index = (uint64_t)blockIdx.x * blockDim.x + threadIdx.x;
    if (index < elements && values[index] < 0.0)
        values[index] = 0.0;
}
