// def cuda/_fill4(R float64 #first, R float64 #second, R float64 #third, R float64 #fourth) -> (W [4]float64 #values) on gpu/nvidia

extern "C" __global__ void _fill4(double first, double second, double third, double fourth, double *values) {
    if (blockIdx.x || threadIdx.x) return;
    values[0] = first;
    values[1] = second;
    values[2] = third;
    values[3] = fourth;
}
