#ifdef __CUDACC__
using Word = unsigned long long;

extern "C" __global__ void _sum(const Word *reads, Word *writes, Word rows) {
    const Word row = (Word)blockIdx.x * blockDim.x + threadIdx.x;
    if (row < rows) writes[row] = reads[2 * row] + reads[2 * row + 1];
}
#else
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

extern "C" {
#include "launch.h"
#include <kvlangxvalue/kvlangxvalue.h>

int kvlangLayoutDefineRwkernel(const char *, const char *, const char **, uint32_t, const char **, uint32_t,
                               const uint8_t *, const uint8_t *, int, char *, uint32_t);
int kvlangLayoutCode(const char *, const char *, char *, uint32_t, char *, uint32_t);
void *kvlangLayoutOpenLibrary(const char *, void **);
void kvlangLayoutCloseLibrary(void *);

extern const uint8_t __start_sum[], __stop_sum[];
__attribute__((section("sum"), used, noinline))
int native_sum(const uint64_t *reads, uint64_t *writes, uint8_t *, const MathFunction *, uint64_t *, KVLangTrace *, const uint8_t *) {
    writes[0] = reads[0] + reads[1];
    return 0;
}
}

static constexpr char name[] = "math/_sum";

static void publish(void *space, const kvspace_anchor_t &definition, const RWKernelTarget &target,
                    const uint8_t *code, size_t length, int64_t publication, uint8_t input = RWKERNEL_INT64) {
    std::string owner = name + std::string(target.implementation);
    auto directory = std::string(target.implementation + 1) + "/";
    assert(!kvspaceMakeIndex(space, directory.data(), directory.size(), &definition, KVSPACE_TEXT_STRICT));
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
    uint8_t signature[] = {2, 0, 1, 0, 0, input, RWKERNEL_INT64, RWKERNEL_INT64};
    append(1, type.data(), type.size());
    append(ARCHITECTURE, target.architecture, strlen(target.architecture));
    append(SIGNATURE, signature, sizeof signature);
    append(SOURCE_CTIMES, sources.data(), sources.size());
    append(PUBLICATION, time, sizeof publication);
    uint64_t offset;
    assert(!kvspaceRealloc(space, target.path, strlen(target.path), &definition, KVSPACE_TEXT_STRICT,
                           length, attributes.size(), &offset));
    auto body = kvspaceXvalueInProcessAddress(space) + offset + KVSPACE_XVALUE_HEAD_LEN;
    memcpy(body, code, length);
    memcpy(body + length, attributes.data(), attributes.size());
}

int main(int count, char **arguments) {
    assert(count == 2);
    const RWKernelTarget *gpu = rwkernel_cuda_target();
    assert(gpu);
    std::ifstream image(arguments[1], std::ios::binary);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>{image}, {});
    assert(!bytes.empty());
    char directory[] = "/tmp/kvlang-cuda-XXXXXX";
    assert(mkdtemp(directory));
    auto store = "shm://" + std::string(directory) + "/space";
    char error[1024] = {};
    const char *types[] = {"int64", "int64"};
    assert(!kvlangLayoutDefineRwkernel(store.c_str(), name, types, 2, types, 1, nullptr, nullptr, 0, error, sizeof error));
    const char *source = "def caller(*int64 #a, *int64 #b) -> (*int64 #result) {\n    math/_sum(*a, *b) -> *result\n}\n";
    assert(!kvlangLayoutCode(source, store.c_str(), nullptr, 0, error, sizeof error));
    KVLangRuntime runtime = {};
    void *library = kvlangLayoutOpenLibrary(store.c_str(), &runtime.kvspace);
    assert(library);
    void *space = runtime.kvspace;
    kvspace_anchor_t definition;
    constexpr char path[] = "/lib/math/_sum/";
    assert(!kvspaceAnchorOf(space, path, sizeof path - 1, nullptr, KVSPACE_TEXT_STRICT, &definition));
    auto select = [&](const char *architecture) {
        assert(kvlangXvalueNewAt(space, ".isa", &definition, reinterpret_cast<const uint8_t *>(architecture),
                                strlen(architecture), "[]char/utf8"));
    };
    publish(space, definition, rwkernel_native, __start_sum, __stop_sum - __start_sum, 1);
    publish(space, definition, *gpu, bytes.data(), bytes.size(), 1, RWKERNEL_FLOAT64);
    select(gpu->architecture);
    int rejected = checkrwkernel(&runtime, name);
    if (rejected != -ENOEXEC) fprintf(stderr, "invalid signature: %d\n", rejected);
    assert(rejected == -ENOEXEC);
    publish(space, definition, *gpu, bytes.data(), bytes.size(), 2);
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
    assert(kvlangXvalueNewAt(space, ".implementation/cuda/‥ctime", &definition,
                            reinterpret_cast<const uint8_t *>(&newer), sizeof newer, "int64"));
    assert(launchrwkernel(&runtime, name, inputs, 2, &result, 1) == -ESTALE);
    publish(space, definition, *gpu, bytes.data(), bytes.size(), newer);
    assert(!launchrwkernel(&runtime, name, inputs, 2, &result, 1) && result == 42);
    assert(!unloadrwkernels(&runtime) && !runtime.pages);
    kvlangLayoutCloseLibrary(library);
    std::filesystem::remove_all(directory);
    puts("type, architecture, freshness and unload checks passed");
}
#endif
