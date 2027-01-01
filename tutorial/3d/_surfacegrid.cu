// def cuda/_surfacegrid(R [3]float32 #parameters) -> (W [24576,3]float32 #vertices) on gpu/nvidia

extern "C" __global__ void _surfacegrid(const float *parameters, float *vertices) {
    unsigned index = blockIdx.x * blockDim.x + threadIdx.x;
    if (index >= 24576) return;
    unsigned cell = index / 6;
    unsigned corner = index % 6;
    unsigned column = cell / 32 + (corner == 1 || corner == 2 || corner == 4);
    unsigned row = cell % 32 + (corner == 2 || corner == 4 || corner == 5);
    vertices[3 * index] = column * parameters[0];
    vertices[3 * index + 1] = row * parameters[1];
    vertices[3 * index + 2] = parameters[2];
}
