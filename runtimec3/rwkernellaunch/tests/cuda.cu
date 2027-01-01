#ifdef __CUDACC__
using Word = unsigned long long;

extern "C" __global__ void _sum(const Word *reads, Word *writes, Word rows) {
    const Word row = (Word)blockIdx.x * blockDim.x + threadIdx.x;
    if (row < rows) writes[row] = reads[2 * row] + reads[2 * row + 1];
}

extern "C" __global__ void _prepare(float *source, Word elements, unsigned char *mask) {
    const Word index = (Word)blockIdx.x * blockDim.x + threadIdx.x;
    if (index < elements) {
        source[index] = (float)index + 0.5f;
        mask[index] = index % 2;
    }
}

extern "C" __global__ void _scale(const float *source, Word elements, Word factor, float *result,
                                  Word capacity, unsigned char *mask, Word *length) {
    const Word index = (Word)blockIdx.x * blockDim.x + threadIdx.x;
    if (!index) *length = elements;
    if (index < elements && index < capacity) {
        result[index] = source[index] * factor;
        mask[index] ^= 1;
    }
}
#else
#include <cuda_runtime_api.h>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <filesystem>
#include <fstream>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern "C" {
#include "launch.h"
#include <kvlang/layout.h>
#include <kvlangxvalue/kvlangxvalue.h>

extern const uint8_t __start_sum[], __stop_sum[];
__attribute__((section("sum"), used, noinline))
int native_sum(const uint64_t *reads, uint64_t *writes, uint8_t *, const MathFunction *, uint64_t *, KVLangTrace *, const uint8_t *) {
    writes[0] = reads[0] + reads[1];
    return 0;
}
}

static void test_physical_release(const char *store) {
    KVLangRuntime runtime = {};
    runtime.kvspace = kvspaceConnect(store);
    assert(runtime.kvspace);
    KVLangDeviceMemory memory;
    kvlang_cuda_attach(&runtime, &memory);
    constexpr char key[] = "/physical/tensor";
    uint64_t length;
    assert(!kvspaceKeyEncode(key, sizeof key - 1, nullptr, KVSPACE_TEXT_STRICT, memory.key.encoded,
                             sizeof memory.key.encoded, &length));
    memory.key.path = {memory.key.encoded, length};
    memory.bytes = 256 * 1024 * 1024;
    strcpy(memory.type, "[268435456]uint8");
    assert(!kvlang_cuda_service(&runtime, store));
    assert(kvspaceFree(runtime.kvspace, key, sizeof key - 1, nullptr, KVSPACE_TEXT_STRICT) == -EBUSY);
    assert(kvspaceDeleteTree(runtime.kvspace, "/physical/", 10, nullptr, KVSPACE_TEXT_STRICT) == -EBUSY);
    assert(!kvlang_cuda_check(store, key));
    assert(!kvlang_cuda_detach(&runtime));
    size_t before, after, total;
    assert(cudaMemGetInfo(&before, &total) == cudaSuccess);
    assert(!kvspaceFree(runtime.kvspace, key, sizeof key - 1, nullptr, KVSPACE_TEXT_STRICT));
    assert(cudaMemGetInfo(&after, &total) == cudaSuccess);
    assert(after >= before + memory.bytes);
    assert(kvlang_cuda_check(store, key) == -ENOENT);
    printf("CUDA key deletion returned %zu bytes immediately\n", after - before);
    kvspaceClose(runtime.kvspace);
}

static void publish(void *space, const kvspace_anchor_t &definition, const RWKernelTarget &target,
                    const uint8_t *code, size_t length, int64_t publication, const char *name,
                    std::initializer_list<uint8_t> signature) {
    std::string scope = &target == &rwkernel_native ? "cpu" : "gpu/nvidia";
    auto directory = ".implementation/" + scope + "/" + target.language;
    auto owner = name + ("/" + directory);
    directory += "/";
    for (size_t end = directory.find('/'); end != std::string::npos; end = directory.find('/', end + 1))
        assert(!kvspaceMakeIndex(space, directory.data(), end + 1, &definition, KVSPACE_TEXT_STRICT));
    assert(kvlangXvalueNewAt(space, (directory + "target").c_str(), &definition,
                            reinterpret_cast<const uint8_t *>("compute"), 7, "[]char/utf8"));
    auto timestamp = directory + "‥ctime";
    auto time = reinterpret_cast<const uint8_t *>(&publication);
    assert(kvlangXvalueNewAt(space, timestamp.c_str(), &definition, time, sizeof publication, "int64"));
    std::vector<uint8_t> sources(time, time + sizeof publication);
    sources.insert(sources.end(), owner.begin(), owner.end());
    sources.push_back(0);
    std::vector<uint8_t> attributes;
    auto append = [&](uint8_t tag, const void *value, uint16_t size) {
        attributes.push_back(tag);
        attributes.push_back(size);
        attributes.push_back(size >> 8);
        auto bytes = static_cast<const uint8_t *>(value);
        attributes.insert(attributes.end(), bytes, bytes + size);
    };
    auto type = "[" + std::to_string(length) + "]uint8";
    append(1, type.data(), type.size());
    append(RWKERNEL_ATTRIBUTE_ARCHITECTURE, target.architecture, strlen(target.architecture));
    append(RWKERNEL_ATTRIBUTE_SIGNATURE, signature.begin(), signature.size());
    append(RWKERNEL_ATTRIBUTE_SOURCE_CTIMES, sources.data(), sources.size());
    append(RWKERNEL_ATTRIBUTE_PUBLICATION, time, sizeof publication);
    uint64_t offset;
    assert(!kvspaceRealloc(space, target.path, strlen(target.path), &definition, KVSPACE_TEXT_STRICT,
                           length, attributes.size(), &offset));
    auto body = kvspaceXvalueInProcessAddress(space) + offset + KVSPACE_XVALUE_HEAD_LEN;
    memcpy(body, code, length);
    memcpy(body + length, attributes.data(), attributes.size());
}

static void test_arrays(const char *store, KVLangRuntime &runtime, const RWKernelTarget &gpu,
                        const std::vector<uint8_t> &bytes) {
    char error[1024] = {};
    std::string layout = "bin/rwkernellayout " + std::string(store) +
                         " clang rwkernel/cuda/_h2d.c rwkernel/cuda/_d2h.c"
                         " rwkernel/ndarray/_fill.c rwkernel/ndarray/_at.c";
    assert(!std::system(layout.c_str()));
    const char *inputs[] = {"[+]float32", "int64"};
    const char *outputs[] = {"[+]float32", "[2,129]uint8", "int64"};
    const uint8_t flags[] = {0, 2, 0};
    assert(!kvlangLayoutDefineRwkernel(store, "math/_prepare", nullptr, 0, outputs, 2,
                                       nullptr, nullptr, 0, error, sizeof error));
    assert(!kvlangLayoutDefineRwkernel(store, "math/_scale", inputs, 2, outputs, 3,
                                       nullptr, flags, 0, error, sizeof error));
    const char *source = R"(def transform() -> () {
    source:[2,129]float32, mask:[2,129]uint8 = math/_prepare()
    result:[2,129]float32, mask, length:int64 = math/_scale(source, 3)
    original:[2,129]float32 = cuda/_d2h(source)
    scaled:[2,129]float32 = cuda/_d2h(result)
    flags:[2,129]uint8 = cuda/_d2h(mask)
    uploaded:[2,129]float32 = cuda/_h2d(scaled)
    downloaded:[2,129]float32 = cuda/_d2h(uploaded)
}
def receive(*[2,129]float32 #source) -> (*[2,129]float32 #output) {
    *output = cuda/_d2h(*source)
}
def invalid_input() -> () {
    source:[2,129]float32, mask:[2,129]uint8 = math/_prepare()
    host:[2,129]float32 = cuda/_d2h(source)
    result:[2,129]float32, mask, length:int64 = math/_scale(host, 3)
}
def invalid_transfer() -> () {
    source:[2,129]float32, mask:[2,129]uint8 = math/_prepare()
    invalid:[2,129]float32 = cuda/_h2d(source)
}
def missing_download() -> () {
    host:[1]float64 = [2.5]
    device:[1]float64 = cuda/_h2d(host)
    value:float64 = device[0]
}
def invalid_shape() -> () {
    source:[2,129]float32, mask:[2,129]uint8 = math/_prepare()
    invalid:[258]float32 = cuda/_d2h(source)
}
def initialize() -> (*[2,129]float32 #target) {
    *target, mask:[2,129]uint8 = math/_prepare()
}
def empty() -> () {
    source:[0]float64 = ndarray/_fill()
    device:[0]float64 = cuda/_h2d(source)
    host:[0]float64 = cuda/_d2h(device)
})";
    assert(!kvlangLayoutCode(source, store, nullptr, 0, error, sizeof error));
    std::string calls = "def repeat() -> () {\n    kept:[2,129]float32 = initialize()\n";
    for (int iteration = 0; iteration < 32; ++iteration) calls += "    transform()\n";
    calls += "    result:[2,129]float32 = cuda/_d2h(kept)\n}";
    assert(!kvlangLayoutCode(calls.c_str(), store, nullptr, 0, error, sizeof error));
    void *space = runtime.kvspace;
    auto install = [&](const char *operation, std::initializer_list<uint8_t> signature) {
        kvspace_anchor_t definition;
        std::string path = std::string("/lib/") + operation + "/";
        assert(!kvspaceAnchorOf(space, path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, &definition));
        publish(space, definition, gpu, bytes.data(), bytes.size(), 1, operation, signature);
        assert(kvlangXvalueNewAt(space, ".isa", &definition, reinterpret_cast<const uint8_t *>(gpu.architecture),
                                strlen(gpu.architecture), "[]char/utf8"));
    };
    install("math/_prepare", {0, 0, 2, 0, 0, RWKERNEL_READ_ARRAY, RWKERNEL_WRITE_ARRAY});
    assert(checkrwkernel(&runtime, "math/_prepare") == -ENOEXEC);
    install("math/_scale", {2, 0, 3, 0, 0, RWKERNEL_READ_ARRAY, RWKERNEL_INT64,
                            RWKERNEL_WRITE_ARRAY, RWKERNEL_WRITE_ARRAY, RWKERNEL_INT64});
    assert(checkrwkernel(&runtime, "math/_scale") == -ENOEXEC);
    install("math/_prepare", {0, 0, 2, 0, 0, RWKERNEL_WRITE_ARRAY, RWKERNEL_WRITE_ARRAY});
    install("math/_scale", {2, 0, 3, 0, 0, RWKERNEL_READ_ARRAY, RWKERNEL_INT64,
                            RWKERNEL_WRITE_ARRAY, RWKERNEL_INPLACE_ARRAY, RWKERNEL_INT64});
    uint64_t unbound[2] = {};
    assert(launchrwkernel(&runtime, "math/_prepare", nullptr, 0, unbound, 2) == -EINVAL);
    KVLangDeviceMemory memory;
    kvlang_cuda_attach(&runtime, &memory);
    auto advance = [&](uint64_t identifier, bool single) {
        for (;;) {
            int result = single ? stepvthread(&runtime, identifier) : runvthread(&runtime, identifier);
            if (result != KVLANG_DEVICE) return result;
            result = kvlang_cuda_service(&runtime, store);
            if (result) return interruptvthread(&runtime, identifier, result);
        }
    };
    auto destroy = [&](uint64_t identifier) {
        assert(!destroyvthread(&runtime, identifier));
        assert(!kvlang_cuda_detach(&runtime));
        assert(!memory.mappings && !runtime.device_memory);
        kvlang_cuda_attach(&runtime, &memory);
    };
    uint64_t thread;
    assert(!createvthread(&runtime, "transform", nullptr, 0, 0, &thread));
    assert(!advance(thread, true));
    std::string path = "/vthread/@uint64:" + std::to_string(thread) + "/@uint32:1/";
    kvspace_anchor_t stack;
    assert(!kvspaceAnchorOf(space, path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, &stack));
    auto body = [&](const char *key, const char *type, size_t size) {
        uint64_t offset;
        assert(!kvspaceResolveOffset(space, key, strlen(key), &stack, KVSPACE_TEXT_STRICT, &offset));
        auto wire = kvspaceXvalueInProcessAddress(space) + offset;
        auto head = reinterpret_cast<const kvspaceXvalueHead *>(wire);
        assert(head->bodylen == size && kvspaceXvalueHeadStorage(head) == KVSPACE_STORAGE_INLINE);
        const uint8_t *actual;
        assert(kvlangXvalueAttrLangtype(wire, &actual) == strlen(type) && !memcmp(actual, type, strlen(type)));
        return wire + KVSPACE_XVALUE_HEAD_LEN;
    };
    constexpr size_t elements = 2 * 129;
    auto device = [&](const char *name, const char *type) {
        uint64_t size;
        assert(kvspaceResolveOffset(space, name, strlen(name), &stack, KVSPACE_TEXT_STRICT, &size) == KVSPACE_MANAGED);
        uint8_t snapshot[256];
        kvspace_resource_t resource;
        assert(!kvspaceReadResource(space, name, strlen(name), &stack, KVSPACE_TEXT_STRICT,
                                    &resource, snapshot, sizeof snapshot, &size));
        assert(resource.storage == KVSPACE_STORAGE_DEVICE_MEMORY && resource.descriptor.length == 96);
        auto attributes = static_cast<const uint8_t *>(resource.attributes.data);
        assert(resource.attributes.length == 3 + strlen(type) && attributes[0] == KVLANG_XVALUE_ATTR_TAG_LANGTYPE);
        assert(!memcmp(attributes + 3, type, strlen(type)));
        auto descriptor = static_cast<const uint8_t *>(resource.descriptor.data);
        return std::vector<uint8_t>(descriptor, descriptor + resource.descriptor.length);
    };
    auto original = device("source", "[2,129]float32");
    auto mask = device("mask", "[2,129]uint8");
    KVLangRuntime scheduler = {};
    scheduler.kvspace = space;
    auto bind = [&](const char *name, KVLangBinding &binding) {
        std::string text = path + name;
        uint64_t length;
        assert(!kvspaceKeyEncode(text.data(), text.size(), nullptr, KVSPACE_TEXT_STRICT,
                                 binding.encoded, sizeof binding.encoded, &length));
        binding.path = {binding.encoded, length};
    };
    KVLangBinding read, write;
    uint64_t request;
    bind("received", write);
    bind("mask", read);
    assert(createvthreadbound(&scheduler, "receive", &read.path, 1, &write.path, 1, &request) == -EINVAL);
    bind("source", read);
    assert(!createvthreadbound(&scheduler, "receive", &read.path, 1, &write.path, 1, &request));
    assert(!scheduler.device_memory && !yieldvthread(&scheduler, request));
    assert(!claimvthread(&runtime, request));
    assert(advance(request, false) == KVLANG_DONE);
    assert(!destroyvthread(&runtime, request));
    assert(!advance(thread, true));
    assert(device("mask", "[2,129]uint8") == mask);
    assert(device("source", "[2,129]float32") == original);
    assert(device("result", "[2,129]float32") != original);
    assert(*reinterpret_cast<const uint64_t *>(body("length", "int64", sizeof(uint64_t))) == elements);
    assert(advance(thread, false) == KVLANG_DONE);
    auto input = reinterpret_cast<const float *>(body("original", "[2,129]float32", elements * sizeof(float)));
    assert(!memcmp(input, body("received", "[2,129]float32", elements * sizeof(float)), elements * sizeof(float)));
    auto result = reinterpret_cast<const float *>(body("scaled", "[2,129]float32", elements * sizeof(float)));
    auto flags_host = body("flags", "[2,129]uint8", elements);
    assert(!memcmp(result, body("downloaded", "[2,129]float32", elements * sizeof(float)), elements * sizeof(float)));
    for (size_t index = 0; index < elements; ++index) {
        assert(input[index] == index + 0.5f && result[index] == input[index] * 3);
        assert(flags_host[index] == 1 - index % 2);
    }
    destroy(thread);
    auto reject = [&](const char *name, int status) {
        assert(!createvthread(&runtime, name, nullptr, 0, 0, &thread));
        assert(advance(thread, false) == status);
        destroy(thread);
    };
    reject("invalid_input", -EXDEV);
    reject("invalid_transfer", -EXDEV);
    reject("missing_download", -EXDEV);
    reject("invalid_shape", -EINVAL);
    assert(!createvthread(&runtime, "empty", nullptr, 0, 0, &thread));
    assert(advance(thread, false) == KVLANG_DONE && !memory.mappings);
    destroy(thread);
    assert(!createvthread(&runtime, "repeat", nullptr, 0, 0, &thread));
    int status;
    do {
        status = advance(thread, true);
        unsigned live = 0;
        for (auto mapping = memory.mappings; mapping; mapping = mapping->next) ++live;
        assert(live <= 5);
    } while (!status);
    assert(status == KVLANG_DONE);
    path = "/vthread/@uint64:" + std::to_string(thread) + "/@uint32:1/";
    assert(!kvspaceAnchorOf(space, path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, &stack));
    result = reinterpret_cast<const float *>(body("result", "[2,129]float32", elements * sizeof(float)));
    for (size_t index = 0; index < elements; ++index) assert(result[index] == index + 0.5f);
    destroy(thread);
    uint64_t threads[10];
    for (auto &identifier : threads) {
        assert(!createvthread(&runtime, "transform", nullptr, 0, 0, &identifier));
        assert(!advance(identifier, true));
    }
    for (auto identifier : threads) {
        assert(advance(identifier, false) == KVLANG_DONE);
        destroy(identifier);
    }
    assert(!memory.mappings);
    assert(!createvthread(&runtime, "transform", nullptr, 0, 0, &thread));
    assert(!advance(thread, true));
    auto mappings = memory.mappings;
    assert(mappings && !unloadrwkernels(&runtime) && memory.mappings == mappings);
    assert(!kvlang_cuda_detach(&runtime));
    kvlang_cuda_attach(&runtime, &memory);
    assert(!advance(thread, true));
    assert(advance(thread, false) == KVLANG_DONE);
    destroy(thread);
    assert(!kvlang_cuda_detach(&runtime));
    puts("device float32 read/write, uint8 inplace, scalar arguments and explicit tensor transfers passed");
}

int main(int count, char **arguments) {
    assert(count == 2);
    char directory[] = "/tmp/kvlang-cuda-XXXXXX";
    assert(mkdtemp(directory));
    auto store = "shm://" + std::string(directory) + "/space";
    int ready[2];
    assert(!pipe(ready));
    pid_t holder = fork();
    assert(holder >= 0);
    if (!holder) {
        assert(!prctl(PR_SET_PDEATHSIG, SIGTERM));
        close(ready[0]);
        assert(dup2(ready[1], STDOUT_FILENO) == STDOUT_FILENO);
        close(ready[1]);
        _exit(kvlang_cuda_holder(store.c_str(), false) ? 1 : 0);
    }
    close(ready[1]);
    char message[128];
    ssize_t length = read(ready[0], message, sizeof message);
    assert(length > 0 && std::string(message, length) == "holder ready " + store + "\n");
    close(ready[0]);
    test_physical_release(store.c_str());
    const RWKernelTarget *gpu = rwkernel_cuda_target();
    assert(gpu);
    std::ifstream image(arguments[1], std::ios::binary);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>{image}, {});
    assert(!bytes.empty());
    char error[1024] = {};
    static constexpr char name[] = "math/_sum";
    const char *types[] = {"int64", "int64"};
    assert(!kvlangLayoutDefineRwkernel(store.c_str(), name, types, 2, types, 1, nullptr, nullptr, 0, error, sizeof error));
    const char *source = "def caller(*int64 #a, *int64 #b) -> (*int64 #result) {\n    *result = math/_sum(*a, *b)\n}\n";
    assert(!kvlangLayoutCode(source, store.c_str(), nullptr, 0, error, sizeof error));
    KVLangRuntime runtime = {};
    auto library = kvlangLayoutOpenLibrary(store.c_str(), &runtime.kvspace);
    assert(library);
    void *space = runtime.kvspace;
    kvspace_anchor_t definition;
    constexpr char path[] = "/lib/math/_sum/";
    assert(!kvspaceAnchorOf(space, path, sizeof path - 1, nullptr, KVSPACE_TEXT_STRICT, &definition));
    auto select = [&](const char *architecture) {
        assert(kvlangXvalueNewAt(space, ".isa", &definition, reinterpret_cast<const uint8_t *>(architecture),
                                strlen(architecture), "[]char/utf8"));
    };
    std::initializer_list<uint8_t> signature = {2, 0, 1, 0, 0, RWKERNEL_INT64, RWKERNEL_INT64, RWKERNEL_INT64};
    publish(space, definition, rwkernel_native, __start_sum, __stop_sum - __start_sum, 1, name, signature);
    publish(space, definition, *gpu, bytes.data(), bytes.size(), 1, name,
            {2, 0, 1, 0, 0, RWKERNEL_FLOAT64, RWKERNEL_INT64, RWKERNEL_INT64});
    select(gpu->architecture);
    int rejected = checkrwkernel(&runtime, name);
    if (rejected != -ENOEXEC) fprintf(stderr, "invalid signature: %d\n", rejected);
    assert(rejected == -ENOEXEC);
    publish(space, definition, *gpu, bytes.data(), bytes.size(), 2, name, signature);
    auto artifact = std::string(path) + gpu->path;
    int status = checkrwkernel(&runtime, name);
    if (status) fprintf(stderr, "%s: %s (%d)\n", artifact.c_str(), strerror(-status), status);
    assert(!status);
    assert(loadrwkernel(&runtime, "/lib/math/_sum/" RWKERNEL_CPU_PATH) == -ENOEXEC);
    assert(!loadrwkernel(&runtime, artifact.c_str()));
    assert(loadrwkernel(&runtime, artifact.c_str()) == -EEXIST);
    auto page = runtime.pages;
    uint64_t inputs[] = {13, 29}, result = 0;
    uint8_t tags[] = {RWKERNEL_FLOAT64, RWKERNEL_INT64, 0};
    assert(launchrwkerneltyped(&runtime, name, inputs, 2, &result, 1, tags) == -EINVAL);
    assert(!launchrwkernel(&runtime, name, inputs, 2, &result, 1) && result == 42);
    constexpr size_t rows = 1025;
    std::vector<uint64_t> reads(2 * rows), writes(rows);
    for (size_t i = 0; i < reads.size(); ++i) reads[i] = 7 * i;
    assert(!launchrwkernelbatch(&runtime, name, reads.data(), 2, writes.data(), 1, rows));
    for (size_t i = 0; i < rows; ++i) assert(writes[i] == reads[2 * i] + reads[2 * i + 1]);
    assert(page == runtime.pages && page->target == gpu);
    printf("%s scalar=42 batch=%zu cached\n", artifact.c_str(), rows);
    for (const RWKernelTarget *target : {&rwkernel_native, gpu}) {
        select(target->architecture);
        uint64_t thread;
        result = 0;
        assert(!createvthread(&runtime, "caller", inputs, 2, 1, &thread));
        assert(runvthread(&runtime, thread) == KVLANG_DONE);
        assert(!readvthreadresults(&runtime, thread, &result, 1) && result == 42);
        assert(runtime.pages && runtime.pages->target == target);
        assert(!destroyvthread(&runtime, thread));
        printf("caller -> %s%s = %lu\n", path, target->path, result);
    }
    select(("gpu/other/" + std::string(gpu->path + 4)).c_str());
    assert(launchrwkernel(&runtime, name, inputs, 2, &result, 1) == -ENOEXEC);
    select(gpu->architecture);
    assert(!loadrwkernel(&runtime, artifact.c_str()));
    int64_t newer = 3;
    assert(kvlangXvalueNewAt(space, ".implementation/gpu/nvidia/cuda/‥ctime", &definition,
                            reinterpret_cast<const uint8_t *>(&newer), sizeof newer, "int64"));
    assert(launchrwkernel(&runtime, name, inputs, 2, &result, 1) == -ESTALE);
    publish(space, definition, *gpu, bytes.data(), bytes.size(), newer, name, signature);
    assert(!launchrwkernel(&runtime, name, inputs, 2, &result, 1) && result == 42);
    test_arrays(store.c_str(), runtime, *gpu, bytes);
    assert(!unloadrwkernels(&runtime) && !runtime.pages);
    kvlangLayoutCloseLibrary(library);
    assert(!kill(holder, SIGTERM));
    int result_status;
    assert(waitpid(holder, &result_status, 0) == holder && !result_status);
    std::filesystem::remove_all(directory);
    puts("type, architecture, freshness and unload checks passed");
}
#endif
