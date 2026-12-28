#include "launch.h"
#include "rwkernel_slot.h"

#include <cuda.h>
#include <cuda_runtime_api.h>
#include <elf.h>
#include <kvspace/kvspace_xvalue.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    dim3 grid, block;
    uint32_t shared_bytes;
} CudaLaunch;

_Static_assert(sizeof(CudaLaunch) == 7 * sizeof(uint32_t), "CUDA launch layout");

typedef struct {
    RWKernelPage page;
    CudaLaunch launch;
    cudaLibrary_t library;
    cudaKernel_t function;
    uint64_t *buffer;
    size_t capacity;
    int device;
    unsigned array_arguments;
    RWKernelParameter parameters[];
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

static int reserve_buffer(CudaProgram *program, size_t bytes) {
    if (bytes > program->capacity) {
        int status = cuda_status(cudaFree(program->buffer));
        if (status) return status;
        program->buffer = NULL;
        program->capacity = 0;
        status = cuda_status(cudaMalloc((void **)&program->buffer, bytes));
        if (status) return status;
        program->capacity = bytes;
    }
    return 0;
}

int rwkernel_cuda_allocate(KVLangRuntime *runtime, KVLangSlice path, const char *type, size_t bytes) {
    KVLangDeviceMemory *memory = runtime->device_memory;
    if (!memory) return -ENOTCONN;
    size_t length = strlen(type);
    if (path.length > sizeof memory->key.encoded || length >= sizeof memory->type) return -ENAMETOOLONG;
    memcpy(memory->key.encoded, path.data, path.length);
    memory->key.path = (KVLangSlice){memory->key.encoded, path.length};
    memcpy(memory->type, type, length + 1);
    memory->bytes = bytes;
    memory->descriptor = NULL;
    return KVLANG_DEVICE;
}

static int device_address(KVLangRuntime *runtime, const uint8_t *descriptor, size_t bytes,
                          int device, bool writable, void **address) {
    KVLangDeviceMemory *memory = runtime->device_memory;
    if (!memory) return -ENOTCONN;
    if (!bytes) {
        *address = NULL;
        return 0;
    }
    for (KVLangDeviceMapping *entry = memory->mappings; entry; entry = entry->next) {
        if (memcmp(entry->descriptor, descriptor, memory->descriptor_size)) continue;
        if (entry->device != device) return -EXDEV;
        if (entry->bytes != bytes) return -EBADMSG;
        if (writable && !entry->writable) continue;
        *address = entry->address;
        return 0;
    }
    memory->descriptor = descriptor;
    memory->bytes = bytes;
    memory->device = device;
    memory->writable = writable;
    return KVLANG_DEVICE;
}

int rwkernel_cuda_transfer(const RWKernelCall *call, int source_storage) {
    if (call->count != 1) return -EINVAL;
    KVLangSlot source = call->inputs[0];
    if (source.storage != source_storage) return -EXDEV;
    if (!slot_type_matches((KVLangSlice){(const uint8_t *)call->type, strlen(call->type)}, source.type))
        return -EINVAL;
    CompactShape shape;
    int status = compact_shape(source.type, NULL, 0, NULL, &shape);
    if (status) return status;
    bool upload = source_storage == KVSPACE_STORAGE_INLINE;
    if (upload && source.body.length != shape.bytes) return -EBADMSG;
    char type[source.type.length + 1];
    memcpy(type, source.type.data, source.type.length);
    type[source.type.length] = 0;
    int device;
    status = cuda_status(cudaGetDevice(&device));
    if (status) return status;
    const uint8_t *descriptor = source.body.data;
    if (upload) {
        uint64_t offset;
        status = kvspaceResolveOffset(call->space, call->destination.data, call->destination.length,
                                      call->anchor, KVSPACE_KEY_BINARY, &offset);
        if (status == -ENOENT)
            return rwkernel_cuda_allocate(call->runtime, call->destination, type, shape.bytes);
        if (status != KVSPACE_MANAGED) return status ? status : -EXDEV;
        KVLangSlot target;
        status = device_snapshot(call->runtime->device_memory, call->space, call->anchor,
                                 call->destination.data, call->destination.length, KVSPACE_KEY_BINARY, &target);
        if (status) return status;
        if (!slot_is(target.type, type)) return -EINVAL;
        descriptor = target.body.data;
    }
    void *address;
    status = device_address(call->runtime, descriptor, shape.bytes, device, upload, &address);
    if (status) return status;
    if (upload)
        return shape.bytes ? cuda_status(cudaMemcpy(address, source.body.data, shape.bytes, cudaMemcpyHostToDevice)) : 0;
    uint8_t *wire = kvlangXvalueNewKey(call->space, call->destination.data, call->destination.length, call->anchor,
                                       KVSPACE_KEY_BINARY, NULL, shape.bytes, type);
    if (!wire) return -ENOMEM;
    return shape.bytes ? cuda_status(cudaMemcpy(wire + KVSPACE_XVALUE_HEAD_LEN, address, shape.bytes, cudaMemcpyDeviceToHost)) : 0;
}

enum { THREADS_PER_BLOCK = 128 };

static int launch_cuda(CudaProgram *program, size_t elements, void **arguments) {
    CudaLaunch launch = program->launch;
    if (!launch.grid.x) {
        launch.grid = (dim3){(unsigned)((elements + THREADS_PER_BLOCK - 1) / THREADS_PER_BLOCK), 1, 1};
        launch.block = (dim3){THREADS_PER_BLOCK, 1, 1};
    }
    return cuda_status(cudaLaunchKernel((const void *)program->function, launch.grid, launch.block,
                                        arguments, launch.shared_bytes, NULL));
}

static int execute_arrays(KVLangRuntime *runtime, CudaProgram *program, const RWKernel *kernel,
                          const uint64_t *reads, uint64_t *writes) {
    const unsigned inputs = kernel->read_count, slots = inputs + kernel->write_count;
    void *addresses[slots], *arguments[program->array_arguments];
    size_t work = 0;
    unsigned next = 0;
    int status;
    for (unsigned index = 0; index < slots; ++index) {
        if (!rwkernel_array_parameter(kernel->signature[index])) {
            if (index < inputs) {
                arguments[next++] = (void *)&reads[index];
                continue;
            }
            status = reserve_buffer(program, kernel->write_count * sizeof *writes);
            if (status) return status;
            addresses[index] = program->buffer + (index - inputs);
            arguments[next++] = &addresses[index];
            if (!work) work = 1;
            continue;
        }
        uintptr_t value = index < inputs ? reads[index] : writes[index - inputs];
        if (!value) return -ENODATA;
        const KVLangArrayBinding *array = (const KVLangArrayBinding *)value;
        RWKernelParameter parameter = program->parameters[index];
        if (array->elements > UINT32_MAX / parameter.element_width) return -EOVERFLOW;
        status = device_address(runtime, array->data, array->elements * parameter.element_width,
                                program->device, index >= inputs, &addresses[index]);
        if (status) return status;
        arguments[next++] = &addresses[index];
        if (parameter.variable_length) arguments[next++] = (void *)&array->elements;
        if (index >= inputs && array->elements > work) work = array->elements;
    }
    if (!work) return 0;
    status = launch_cuda(program, work, arguments);
    if (status) return status;
    for (unsigned index = inputs; index < slots; ++index) {
        if (rwkernel_array_parameter(kernel->signature[index])) continue;
        status = cuda_status(cudaMemcpy(writes + (index - inputs), addresses[index], sizeof *writes, cudaMemcpyDeviceToHost));
        if (status) return status;
    }
    return 0;
}

static int execute_cuda(KVLangRuntime *runtime, const RWKernel *kernel, const uint64_t *reads, uint64_t *writes,
                        size_t rows, uint8_t *types, const KVLangBindings *bindings) {
    (void)bindings;
    (void)types;
    CudaProgram *program = (CudaProgram *)kernel->page;
    int device;
    int status = cuda_status(cudaGetDevice(&device));
    if (status) return status;
    if (device != program->device) return -EXDEV;
    if (program->array_arguments) return execute_arrays(runtime, program, kernel, reads, writes);
    const size_t width = kernel->read_count + kernel->write_count;
    if (rows > SIZE_MAX / sizeof(uint64_t) / width || rows > (size_t)INT32_MAX * THREADS_PER_BLOCK)
        return -EOVERFLOW;
    status = reserve_buffer(program, rows * width * sizeof(uint64_t));
    if (status) return status;
    uint64_t *input = program->buffer;
    uint64_t *output = input + rows * kernel->read_count;
    uint64_t count = rows;
    if (kernel->read_count) {
        status = cuda_status(cudaMemcpy(input, reads, rows * kernel->read_count * sizeof *input, cudaMemcpyHostToDevice));
        if (status) return status;
    }
    void *arguments[] = {&input, &output, &count};
    status = launch_cuda(program, rows, arguments);
    if (status) return status;
    status = cuda_status(cudaMemcpy(writes, output, rows * kernel->write_count * sizeof *output, cudaMemcpyDeviceToHost));
    return status;
}

static int verify_parameters(CudaProgram *program, unsigned architecture, unsigned expected) {
    cudaKernel_t function = program->function;
    struct cudaFuncAttributes attributes;
    if (cudaFuncGetAttributes(&attributes, (const void *)function) != cudaSuccess ||
        (unsigned)attributes.binaryVersion != architecture) return -ENOEXEC;
    const CudaLaunch *launch = &program->launch;
    if (launch->grid.x) {
        uint64_t threads = (uint64_t)launch->block.x * launch->block.y * launch->block.z;
        if (threads > (unsigned)attributes.maxThreadsPerBlock) return -ENOEXEC;
        if (launch->shared_bytes > (unsigned)attributes.maxDynamicSharedSizeBytes &&
            cudaKernelSetAttributeForDevice(function, cudaFuncAttributeMaxDynamicSharedMemorySize,
                                            launch->shared_bytes, program->device) != cudaSuccess) return -ENOEXEC;
    }
    typedef CUresult (CUDAAPI *ParameterCount)(CUkernel, size_t *);
    void *query;
    if (cudaGetDriverEntryPointByVersion("cuKernelGetParamCount", &query, 13020, cudaEnableDefault, NULL) != cudaSuccess ||
        !query) return -ENOTSUP;
    size_t count, offset, size;
    if (((ParameterCount)query)(function, &count) != CUDA_SUCCESS || count != expected) return -ENOEXEC;
    for (unsigned index = 0; index < expected; ++index)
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
        !kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_REGION_BINDINGS, &metadata, &length) ||
        !kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_MATH_FUNCTIONS, &metadata, &length) ||
        !kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_FRAME_LAYOUT, &metadata, &length)) return -ENOEXEC;
    const unsigned slots = kernel->read_count + kernel->write_count;
    RWKernelParameter layout[slots];
    int status = rwkernel_check_parameters(runtime->kvspace, kernel, layout);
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
    unsigned parameters = slots;
    bool arrays = false;
    for (unsigned index = 0; index < slots; ++index) {
        arrays |= rwkernel_array_parameter(kernel->signature[index]);
        parameters += layout[index].variable_length;
    }
    CudaLaunch launch = {0};
    if (!kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_CUDA_LAUNCH, &metadata, &length)) {
        if (!arrays || length != sizeof launch) return -ENOEXEC;
        memcpy(&launch, metadata, sizeof launch);
        struct cudaDeviceProp properties;
        int device;
        if (cudaGetDevice(&device) != cudaSuccess || cudaGetDeviceProperties(&properties, device) != cudaSuccess)
            return -ENODEV;
        unsigned grid[] = {launch.grid.x, launch.grid.y, launch.grid.z};
        unsigned block[] = {launch.block.x, launch.block.y, launch.block.z};
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!grid[axis] || grid[axis] > (unsigned)properties.maxGridSize[axis] ||
                !block[axis] || block[axis] > (unsigned)properties.maxThreadsDim[axis]) return -ENOEXEC;
        }
        if ((uint64_t)block[0] * block[1] * block[2] > (unsigned)properties.maxThreadsPerBlock ||
            launch.shared_bytes > properties.sharedMemPerBlockOptin) return -ENOEXEC;
    }
    if (!load) return 0;
    CudaProgram *program = calloc(1, sizeof *program + sizeof layout);
    if (!program) return -ENOMEM;
    program->launch = launch;
    if (arrays) {
        program->array_arguments = parameters;
        memcpy(program->parameters, layout, sizeof layout);
    }
    status = cuda_status(cudaGetDevice(&program->device));
    if (!status) status = cuda_status(cudaLibraryLoadData(&program->library, bytes, NULL, NULL, 0, NULL, NULL, 0));
    const char *symbol = strrchr(kernel->name, '/');
    if (!status && cudaLibraryGetKernel(&program->function, program->library,
                                        symbol ? symbol + 1 : kernel->name) != cudaSuccess) status = -ENOEXEC;
    if (!status) status = verify_parameters(program, architecture, arrays ? parameters : 3);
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
