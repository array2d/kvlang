// def cuda/_fill4(float64 #first, float64 #second, float64 #third, float64 #fourth) -> ([4]float64 #values) on gpu/nvidia

extern "C" __global__ void _fill4(double first, double second, double third, double fourth, double *values) {
    if (blockIdx.x || threadIdx.x) return;
    values[0] = first;
    values[1] = second;
    values[2] = third;
    values[3] = fourth;
}
