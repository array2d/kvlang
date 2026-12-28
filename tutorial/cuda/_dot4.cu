// def cuda/_dot4(float64 #left0, float64 #left1, float64 #left2, float64 #left3, float64 #right0, float64 #right1, float64 #right2, float64 #right3) -> (float64 #product)
#include <stdint.h>

extern "C" __global__ void _dot4(const double *reads, double *writes, uint64_t rows) {
    const uint64_t row = (uint64_t)blockIdx.x * blockDim.x + threadIdx.x;
    if (row >= rows) return;
    const double *left = reads + 8 * row;
    const double *right = left + 4;
    double product = 0.0;
    for (int index = 0; index < 4; ++index)
        product += left[index] * right[index];
    writes[row] = product;
}
