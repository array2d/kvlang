// def cuda/_dot4(R [4]float64 #left, R [4]float64 #right) -> (W [1]float64 #product) on gpu/nvidia

extern "C" __global__ void _dot4(const double *left, const double *right, double *result) {
    if (threadIdx.x || threadIdx.y || threadIdx.z || blockIdx.x || blockIdx.y || blockIdx.z) return;
    double product = 0.0;
    for (int index = 0; index < 4; ++index)
        product += left[index] * right[index];
    result[0] = product;
}
