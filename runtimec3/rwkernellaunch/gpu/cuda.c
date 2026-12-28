#include "launch.h"

#include <cuda.h>
#include <cuda_runtime_api.h>
#include <elf.h>
#include <kvspace/kvspace_xvalue.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    RWKernelPage page;
    cudaLibrary_t library;
    cudaKernel_t function;
    uint64_t *buffer;
    size_t capacity;
    int device;
} CudaProgram;

static int cuda_status(cudaError_t status) {
    switch (status) {
    case cudaSuccess: return 0;
    case cudaErrorMemoryAllocation: return -ENOMEM;
    case cudaErrorNoDevice:
    case cudaErrorInvalidDevice:
    case cudaErrorInsufficientDriver: return -ENODEV;
    case cudaErrorInvalidDeviceFunction:
    case cudaErrorInvalidKernelImage:
    case cudaErrorNoKernelImageForDevice:
    case cudaErrorSymbolNotFound: return -ENOEXEC;
    default: return -EIO;
    }
}

static int unload_cuda(RWKernelPage *page) {
    CudaProgram *program = (CudaProgram *)page;
    int status = cuda_status(cudaFree(program->buffer));
    int library = cuda_status(cudaLibraryUnload(program->library));
    return status ? status : library;
}

static int execute_cuda(KVLangRuntime *runtime, const RWKernel *kernel, const uint64_t *reads, uint64_t *writes,
                        size_t rows, uint8_t *types, const KVLangBindings *bindings) {
    (void)runtime;
    (void)bindings;
    (void)types;
    CudaProgram *program = (CudaProgram *)kernel->page;
    int device;
    int status = cuda_status(cudaGetDevice(&device));
    if (status) return status;
    if (device != program->device) return -EXDEV;
    const size_t width = kernel->read_count + kernel->write_count;
    const unsigned threads = 128;
    if (rows > SIZE_MAX / sizeof(uint64_t) / width || rows > (size_t)INT32_MAX * threads) return -EOVERFLOW;
    const size_t bytes = rows * width * sizeof(uint64_t);
    if (bytes > program->capacity) {
        status = cuda_status(cudaFree(program->buffer));
        if (status) return status;
        program->buffer = NULL;
        program->capacity = 0;
        status = cuda_status(cudaMalloc((void **)&program->buffer, bytes));
        if (status) return status;
        program->capacity = bytes;
    }
    uint64_t *input = program->buffer;
    uint64_t *output = input + rows * kernel->read_count;
    uint64_t count = rows;
    if (kernel->read_count) {
        status = cuda_status(cudaMemcpy(input, reads, rows * kernel->read_count * sizeof *input, cudaMemcpyHostToDevice));
        if (status) return status;
    }
    void *arguments[] = {&input, &output, &count};
    dim3 grid = {(unsigned)((rows + threads - 1) / threads), 1, 1};
    dim3 block = {threads, 1, 1};
    status = cuda_status(cudaLaunchKernel((const void *)program->function, grid, block, arguments, 0, NULL));
    if (status) return status;
    status = cuda_status(cudaMemcpy(writes, output, rows * kernel->write_count * sizeof *output, cudaMemcpyDeviceToHost));
    return status;
}

static int verify_parameters(cudaKernel_t function, unsigned architecture) {
    struct cudaFuncAttributes attributes;
    if (cudaFuncGetAttributes(&attributes, (const void *)function) != cudaSuccess ||
        (unsigned)attributes.binaryVersion != architecture) return -ENOEXEC;
    typedef CUresult (CUDAAPI *ParameterCount)(CUkernel, size_t *);
    void *query;
    if (cudaGetDriverEntryPointByVersion("cuKernelGetParamCount", &query, 13020, cudaEnableDefault, NULL) != cudaSuccess ||
        !query) return -ENOTSUP;
    size_t count, offset, size;
    if (((ParameterCount)query)(function, &count) != CUDA_SUCCESS || count != 3) return -ENOEXEC;
    for (unsigned index = 0; index < 3; ++index)
        if (cudaFuncGetParamInfo((const void *)function, index, &offset, &size) != cudaSuccess ||
            size != sizeof(uint64_t) || offset != index * size) return -ENOEXEC;
    return 0;
}

typedef struct {
    RWKernelTarget target;
    unsigned architecture;
} CudaTarget;

static int prepare_cuda(KVLangRuntime *runtime, RWKernel *kernel, const RWKernelTarget *target,
                        const uint8_t *wire, uint64_t total, bool load) {
    const uint8_t *metadata;
    uint16_t length;
    if (kernel->flags ||
        !kvspaceXvalueGetAttr(wire, total, REGION_BINDINGS, &metadata, &length) ||
        !kvspaceXvalueGetAttr(wire, total, MATH_FUNCTIONS, &metadata, &length) ||
        !kvspaceXvalueGetAttr(wire, total, FRAME_LAYOUT, &metadata, &length)) return -ENOEXEC;
    int status = rwkernel_check_scalar_parameters(runtime->kvspace, kernel);
    if (status) return status;
    const uint8_t *bytes = wire + KVSPACE_XVALUE_HEAD_LEN;
    uint64_t size = ((const kvspaceXvalueHead *)wire)->bodylen;
    Elf64_Ehdr header;
    if (size < sizeof header) return -ENOEXEC;
    memcpy(&header, bytes, sizeof header);
    if (memcmp(header.e_ident, ELFMAG, SELFMAG) || header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB || header.e_machine != EM_CUDA ||
        header.e_phoff > size || header.e_shoff > size ||
        size - header.e_phoff < (uint64_t)header.e_phnum * header.e_phentsize ||
        size - header.e_shoff < (uint64_t)header.e_shnum * header.e_shentsize) return -ENOEXEC;
    unsigned architecture = header.e_flags & 255;
    if (architecture != ((const CudaTarget *)target)->architecture) return -ENOEXEC;
    if (!load) return 0;
    CudaProgram *program = calloc(1, sizeof *program);
    if (!program) return -ENOMEM;
    status = cuda_status(cudaGetDevice(&program->device));
    if (!status) status = cuda_status(cudaLibraryLoadData(&program->library, bytes, NULL, NULL, 0, NULL, NULL, 0));
    const char *symbol = strrchr(kernel->name, '/');
    if (!status && cudaLibraryGetKernel(&program->function, program->library,
                                        symbol ? symbol + 1 : kernel->name) != cudaSuccess) status = -ENOEXEC;
    if (!status) status = verify_parameters(program->function, architecture);
    if (status) {
        if (program->library) cudaLibraryUnload(program->library);
        free(program);
        return status;
    }
    program->page = (RWKernelPage){target, kernel, runtime->pages};
    kernel->page = &program->page;
    runtime->pages = kernel->page;
    return 0;
}

const RWKernelTarget *rwkernel_cuda_target(void) {
#define CUDA_TARGET(family, code) {{ "gpu/nvidia/" #family "/sm_" #code, "gpu/sm_" #code, \
                                     "/.implementation/cuda", prepare_cuda, execute_cuda, unload_cuda }, code}
    static const CudaTarget targets[] = {
        CUDA_TARGET(turing, 75),
        CUDA_TARGET(ampere, 80),
        CUDA_TARGET(ampere, 86),
        CUDA_TARGET(ampere, 87),
        CUDA_TARGET(ada, 89),
        CUDA_TARGET(hopper, 90),
        CUDA_TARGET(blackwell, 100),
        CUDA_TARGET(blackwell, 120),
    };
#undef CUDA_TARGET
    int device, major, minor;
    if (cudaGetDevice(&device) != cudaSuccess ||
        cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor, device) != cudaSuccess ||
        cudaDeviceGetAttribute(&minor, cudaDevAttrComputeCapabilityMinor, device) != cudaSuccess) return NULL;
    for (size_t i = 0; i < sizeof targets / sizeof *targets; ++i)
        if (targets[i].architecture == (unsigned)(major * 10 + minor)) return &targets[i].target;
    return NULL;
}
