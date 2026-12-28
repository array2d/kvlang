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
    RWKernelPage page;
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

typedef struct {
    const uint8_t *handle;
    void *address;
    size_t bytes;
    uint64_t thread;
    uint32_t stack;
    int device;
} CudaTensor;

struct CudaTensors {
    size_t count, capacity;
    CudaTensor entries[];
};

static int tensor_owner(KVLangSlice path, CudaTensor *tensor) {
    uint64_t count;
    int status = kvspaceKeyDecode(path.data, path.length, NULL, KVSPACE_KEY_BINARY, NULL, 0, &count);
    if (status) return status;
    kvspace_segment_t segments[count];
    status = kvspaceKeyDecode(path.data, path.length, NULL, KVSPACE_KEY_BINARY, segments, count, &count);
    if (status) return status;
    if (count >= 3 && segments[0].type == KVSPACE_STRING && segments[0].length == 7 &&
        !memcmp(segments[0].data, "vthread", 7) && segments[1].type == KVSPACE_UINT64) {
        memcpy(&tensor->thread, segments[1].data, sizeof tensor->thread);
        if (segments[2].type == KVSPACE_UINT32)
            memcpy(&tensor->stack, segments[2].data, sizeof tensor->stack);
    }
    return 0;
}

int rwkernel_cuda_allocate(KVLangRuntime *runtime, KVLangSlice path, const char *type, size_t bytes) {
    CudaTensor tensor = {.bytes = bytes};
    int status = tensor_owner(path, &tensor);
    if (status) return status;
    struct CudaTensors *table = runtime->cuda_tensors;
    if (!table || table->count == table->capacity) {
        size_t count = table ? table->count : 0;
        size_t capacity = count ? count * 2 : 16;
        table = realloc(table, sizeof *table + capacity * sizeof tensor);
        if (!table) return -ENOMEM;
        table->count = count;
        memset(table->entries + table->count, 0, (capacity - table->count) * sizeof tensor);
        table->capacity = capacity;
        runtime->cuda_tensors = table;
    }
    uint64_t index = 0;
    while (table->entries[index].handle) ++index;
    status = cuda_status(cudaGetDevice(&tensor.device));
    if (!status && bytes) status = cuda_status(cudaMalloc(&tensor.address, bytes));
    if (status) return status;
    uint8_t *wire = kvlangXvalueNewKey(runtime->kvspace, path.data, path.length, NULL, KVSPACE_KEY_BINARY,
                                       (const uint8_t *)&index, sizeof index, type);
    if (!wire) {
        cudaFree(tensor.address);
        return -ENOMEM;
    }
    kvspaceXvalueHeadSetStorage((kvspaceXvalueHead *)wire, KVSPACE_STORAGE_DEVICE_MEMORY);
    tensor.handle = wire + KVSPACE_XVALUE_HEAD_LEN;
    table->entries[index] = tensor;
    ++table->count;
    return 0;
}

int rwkernel_cuda_release(KVLangRuntime *runtime, uint64_t identifier, uint32_t stack) {
    struct CudaTensors *table = runtime->cuda_tensors;
    if (!table) return 0;
    int status = 0;
    for (size_t index = 0; index < table->capacity; ++index) {
        CudaTensor *tensor = &table->entries[index];
        if (!tensor->handle || (identifier && identifier != tensor->thread) || (stack && stack != tensor->stack))
            continue;
        int result = cuda_status(cudaFree(tensor->address));
        if (!status) status = result;
        tensor->handle = NULL;
        --table->count;
    }
    if (!table->count) {
        free(table);
        runtime->cuda_tensors = NULL;
    }
    return status;
}

static int device_address(KVLangRuntime *runtime, const uint8_t *handle, size_t bytes, int device, void **address) {
    struct CudaTensors *table = runtime->cuda_tensors;
    uint64_t index;
    memcpy(&index, handle, sizeof index);
    if (!table || index >= table->capacity || table->entries[index].handle != handle) return -ESTALE;
    const CudaTensor *tensor = &table->entries[index];
    if (tensor->device != device) return -EXDEV;
    if (tensor->bytes != bytes) return -EBADMSG;
    *address = tensor->address;
    return 0;
}

int rwkernel_cuda_transfer(const RWKernelCall *call, int source_storage) {
    if (call->count != 1) return -EINVAL;
    KVLangSlot source = call->inputs[0];
    if (slot_storage(source) != source_storage) return -EXDEV;
    if (!slot_type_matches((KVLangSlice){(const uint8_t *)call->type, strlen(call->type)}, source.type))
        return -EINVAL;
    CompactShape shape;
    int status = compact_shape(source.type, NULL, 0, NULL, &shape);
    if (status) return status;
    bool upload = source_storage == KVSPACE_STORAGE_INLINE;
    if (source.body.length != (upload ? shape.bytes : sizeof(uint64_t))) return -EBADMSG;
    char type[source.type.length + 1];
    memcpy(type, source.type.data, source.type.length);
    type[source.type.length] = 0;
    int device;
    status = cuda_status(cudaGetDevice(&device));
    if (status) return status;
    const uint8_t *handle = source.body.data;
    if (upload) {
        uint8_t *wire;
        KVLangSlice existing;
        status = compact_destination(call, &wire, &existing);
        if (status == -ENOENT) {
            status = rwkernel_cuda_allocate(call->runtime, call->destination, type, shape.bytes);
            if (!status) status = compact_destination(call, &wire, &existing);
        }
        if (status) return status;
        const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
        if (kvspaceXvalueHeadStorage(head) != KVSPACE_STORAGE_DEVICE_MEMORY) return -EXDEV;
        if (head->bodylen != sizeof(uint64_t) || !slot_is(existing, type)) return -EINVAL;
        handle = wire + KVSPACE_XVALUE_HEAD_LEN;
    }
    void *address;
    status = device_address(call->runtime, handle, shape.bytes, device, &address);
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
    dim3 grid = {(unsigned)((elements + THREADS_PER_BLOCK - 1) / THREADS_PER_BLOCK), 1, 1};
    dim3 block = {THREADS_PER_BLOCK, 1, 1};
    return cuda_status(cudaLaunchKernel((const void *)program->function, grid, block, arguments, 0, NULL));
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
                                program->device, &addresses[index]);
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

static int verify_parameters(cudaKernel_t function, unsigned architecture, unsigned expected) {
    struct cudaFuncAttributes attributes;
    if (cudaFuncGetAttributes(&attributes, (const void *)function) != cudaSuccess ||
        (unsigned)attributes.binaryVersion != architecture) return -ENOEXEC;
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
        !kvspaceXvalueGetAttr(wire, total, REGION_BINDINGS, &metadata, &length) ||
        !kvspaceXvalueGetAttr(wire, total, MATH_FUNCTIONS, &metadata, &length) ||
        !kvspaceXvalueGetAttr(wire, total, FRAME_LAYOUT, &metadata, &length)) return -ENOEXEC;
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
    if (!load) return 0;
    CudaProgram *program = calloc(1, sizeof *program + sizeof layout);
    if (!program) return -ENOMEM;
    unsigned parameters = slots;
    bool arrays = false;
    for (unsigned index = 0; index < slots; ++index) {
        arrays |= rwkernel_array_parameter(kernel->signature[index]);
        parameters += layout[index].variable_length;
    }
    if (arrays) {
        program->array_arguments = parameters;
        memcpy(program->parameters, layout, sizeof layout);
    }
    status = cuda_status(cudaGetDevice(&program->device));
    if (!status) status = cuda_status(cudaLibraryLoadData(&program->library, bytes, NULL, NULL, 0, NULL, NULL, 0));
    const char *symbol = strrchr(kernel->name, '/');
    if (!status && cudaLibraryGetKernel(&program->function, program->library,
                                        symbol ? symbol + 1 : kernel->name) != cudaSuccess) status = -ENOEXEC;
    if (!status) status = verify_parameters(program->function, architecture, arrays ? parameters : 3);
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
