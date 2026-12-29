#include "launch.h"
#include "rwkernel_slot.h"
#include <err.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static char directory[] = "/tmp/rwkernelcuda.XXXXXX";
static char source_path[sizeof directory + sizeof "/source.cu"];
static char binary_path[sizeof directory + sizeof "/kernel.cubin"];

static void clean(void) {
    unlink(source_path);
    unlink(binary_path);
    rmdir(directory);
}

static void require(int status, const char *operation) {
    if (status) errx(1, "%s: %s", operation, strerror(status < 0 ? -status : status));
}

static KVLangSlice read_key(void *space, const kvspace_anchor_t *anchor, const char *name, const char *type) {
    uint64_t offset;
    require(kvspaceResolveOffset(space, name, strlen(name), anchor, KVSPACE_TEXT_LITERAL, &offset), name);
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    KVLangSlice actual;
    actual.length = kvlangXvalueAttrLangtype(wire, &actual.data);
    if (!slot_is(actual, type) || !head->bodylen) errx(1, "%s: expected nonempty %s", name, type);
    return (KVLangSlice){wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen};
}

static int64_t source_time(void *space, const kvspace_anchor_t *implementation) {
    KVLangSlice value = read_key(space, implementation, "‥ctime", "int64");
    int64_t created;
    if (value.length != sizeof created) errx(1, "invalid CUDA source time");
    memcpy(&created, value.data, sizeof created);
    if (created <= 0) errx(1, "missing CUDA source time");
    return created;
}

static RWKernel *signature(void *space, const kvspace_anchor_t *library, const char *name, bool explicit_launch) {
    KVLangSlice header = read_key(space, library, name, "def rwkernel");
    if (header.length != 5 || header.data[4]) errx(1, "%s: expected a fixed CUDA signature", name);
    uint16_t reads = header.data[0] | header.data[1] << 8;
    uint16_t writes = header.data[2] | header.data[3] << 8;
    unsigned count = reads + writes;
    if (!writes || count > UINT16_MAX - 5) errx(1, "%s: invalid CUDA signature", name);
    RWKernel *kernel = calloc(1, sizeof *kernel + 5 + count);
    if (!kernel) err(1, "CUDA program");
    kernel->name = name;
    kernel->read_count = reads;
    kernel->write_count = writes;
    char root[KVLANG_PATH_CAPACITY];
    int length = snprintf(root, sizeof root, "%s/", name);
    if (length >= (int)sizeof root) errx(1, "name too long");
    require(kvspaceAnchorOf(space, root, length, library, KVSPACE_TEXT_STRICT, &kernel->definition), name);
    require(kvspaceAnchorOf(space, ".param/", 7, &kernel->definition, KVSPACE_TEXT_LITERAL, &kernel->parameters), ".param/");
    RWKernelParameter layout[count];
    require(rwkernel_parameters(space, kernel, layout), name);
    uint8_t *bytes = (uint8_t *)(kernel + 1);
    memcpy(bytes, header.data, 5);
    bool arrays = false;
    for (unsigned index = 0; index < count; ++index) {
        bytes[index + 5] = layout[index].binding;
        arrays |= rwkernel_array_parameter(layout[index].binding);
    }
    if (explicit_launch && !arrays) errx(1, "%s: --launch requires a compactarray parameter", name);
    kernel->signature = bytes + 5;
    return kernel;
}

static void compile(KVLangSlice source, const RWKernelTarget *target, char **includes, int count) {
    FILE *file = fopen(source_path, "wb");
    if (!file || fwrite(source.data, 1, source.length, file) != source.length || fclose(file)) err(1, "%s", source_path);
    char architecture[32];
    snprintf(architecture, sizeof architecture, "-arch=%s", strrchr(target->path, '/') + 1);
    char *options[] = {"nvcc", "--cubin", architecture, "-O3", "-std=c++17", source_path, "-o", binary_path};
    size_t fixed = sizeof options / sizeof *options;
    char *arguments[fixed + count + 1];
    memcpy(arguments, options, sizeof options);
    memcpy(arguments + fixed, includes, count * sizeof *includes);
    arguments[fixed + count] = NULL;
    pid_t child;
    require(posix_spawnp(&child, arguments[0], NULL, NULL, arguments, environ), "nvcc");
    int status;
    if (waitpid(child, &status, 0) < 0) err(1, "waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status)) errx(1, "nvcc failed");
}

static void attribute(uint8_t *image, uint8_t tag, const void *data, size_t size) {
    size_t capacity = KVSPACE_XVALUE_HEAD_LEN + ((kvspaceXvalueHead *)image)->bodylen + UINT16_MAX;
    uint64_t total;
    if (size > UINT16_MAX || kvspaceXvalueSetAttr(image, capacity, tag, data, size, &total))
        errx(1, "invalid attribute %u", tag);
}

static uint8_t *read_image(const RWKernelTarget *target, const RWKernel *kernel, const char *binding, int64_t created,
                           const uint32_t *launch) {
    FILE *file = fopen(binary_path, "rb");
    struct stat information;
    if (!file || unlink(binary_path) || fstat(fileno(file), &information)) err(1, "%s", binary_path);
    if (information.st_size <= 0) errx(1, "empty CUDA image");
    size_t size = information.st_size;
    uint8_t *image = malloc(KVSPACE_XVALUE_HEAD_LEN + size + UINT16_MAX);
    if (!image) err(1, "CUDA image");
    *(kvspaceXvalueHead *)image = (kvspaceXvalueHead){.bodylen = size};
    if (fread(image + KVSPACE_XVALUE_HEAD_LEN, 1, size, file) != size || fclose(file)) err(1, "%s", binary_path);
    char type[32];
    int length = snprintf(type, sizeof type, "[%zu]uint8", size);
    attribute(image, KVLANG_XVALUE_ATTR_TAG_LANGTYPE, type, length);
    attribute(image, RWKERNEL_ATTRIBUTE_ARCHITECTURE, target->architecture, strlen(target->architecture));
    attribute(image, RWKERNEL_ATTRIBUTE_SIGNATURE, kernel + 1, 5 + kernel->read_count + kernel->write_count);
    char owner[sizeof created + strlen(binding) + 1];
    memcpy(owner, &created, sizeof created);
    strcpy(owner + sizeof created, binding);
    attribute(image, RWKERNEL_ATTRIBUTE_SOURCE_CTIMES, owner, sizeof owner);
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now)) err(1, "clock_gettime");
    int64_t published = now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
    attribute(image, RWKERNEL_ATTRIBUTE_PUBLICATION, &published, sizeof published);
    if (launch) attribute(image, RWKERNEL_ATTRIBUTE_CUDA_LAUNCH, launch, 7 * sizeof *launch);
    return image;
}

static void publish(void *space, const kvspace_anchor_t *library, const char *path, const RWKernelTarget *target,
                    const char *architecture, const uint32_t *launch, char **includes, int include_count) {
    const char *symbol = strrchr(path, '/');
    if (strncmp(path, "/lib/", 5) || !symbol || symbol[1] != '_' || !symbol[2] || strstr(path, "//"))
        errx(1, "expected /lib/.../_name, got %s", path);
    const char *name = path + sizeof "/lib/" - 1;
    RWKernel *kernel = signature(space, library, name, launch != NULL);
    kvspace_anchor_t definition = kernel->definition;
    char binding[RWKERNEL_BINDING_CAPACITY];
    uint64_t offset;
    int status = rwkernel_implementation(space, library, name, "cuda", architecture, binding, &offset);
    if (status == -ENOENT) errx(1, "%s: no CUDA implementation for %s", path, architecture);
    require(status, path);
    char key[KVLANG_PATH_CAPACITY];
    int length = snprintf(key, sizeof key, "%s/", binding);
    kvspace_anchor_t implementation;
    require(kvspaceAnchorOf(space, key, length, library, KVSPACE_TEXT_STRICT, &implementation), binding);
    int64_t created = source_time(space, &implementation);
    if (!slot_is(read_key(space, &implementation, "compiler", "[]char/utf8"), "nvcc") ||
        !slot_is(read_key(space, &implementation, "target", "[]char/utf8"), "compute"))
        errx(1, "%s: expected a CUDA compute implementation for nvcc", path);
    const char *source_directory = binding + strlen(name) + sizeof "/.implementation/" - 1;
    length = snprintf(key, sizeof key, ".src/%s/%s.cu", source_directory, symbol + 2);
    if (length >= (int)sizeof key) errx(1, "%s: source path too long", path);
    KVLangSlice source = read_key(space, &definition, key, "[]char/utf8");
    if (!target) {
        printf("%s (%u -> %u) %s\n", path, kernel->read_count, kernel->write_count, key);
        free(kernel);
        return;
    }
    compile(source, target, includes, include_count);
    uint8_t *image = read_image(target, kernel, binding, created, launch);
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)image;
    KVLangRuntime runtime = {.kvspace = space};
    require(target->prepare(&runtime, kernel, target, image, kvspaceXvalueHeadTotalLen(head), true), path);
    require(rwkernel_release_page(&runtime.pages), path);
    if (rwkernel_implementation(space, library, name, "cuda", architecture, key, &offset) ||
        strcmp(binding, key) || source_time(space, &implementation) != created)
        errx(1, "%s: source changed while compiling", path);
    require(kvspaceMakeIndex(space, "gpu/", 4, &definition, KVSPACE_TEXT_LITERAL), "gpu/");
    require(kvspaceRealloc(space, target->path, strlen(target->path), &definition, KVSPACE_TEXT_LITERAL,
                           head->bodylen, head->attrslen, &offset), target->path);
    memcpy(kvspaceXvalueInProcessAddress(space) + offset + KVSPACE_XVALUE_HEAD_LEN,
           image + KVSPACE_XVALUE_HEAD_LEN, head->bodylen + head->attrslen);
    if (!kvlangXvalueNewAt(space, ".isa", &definition, (const uint8_t *)target->architecture,
                           strlen(target->architecture), "[]char/utf8")) errx(1, "%s: cannot write .isa", path);
    printf("%s/%s  %" PRIu64 " bytes\n", path, target->path, head->bodylen);
    free(image);
}

static void dimensions(const char *text, uint32_t *launch) {
    for (int index = 0; index < 7; ++index) {
        char *end;
        unsigned long value = strtoul(text, &end, 10);
        if (*text < '0' || *text > '9' || value > UINT32_MAX || (index < 6 && !value) ||
            *end != (index < 6 ? ',' : 0)) errx(1, "invalid --launch dimensions");
        launch[index] = value;
        text = end + 1;
    }
}

static bool nvidia_architecture(const char *path) {
    const char prefix[] = "gpu/nvidia";
    if (strncmp(path, prefix, sizeof prefix - 1)) return false;
    path += sizeof prefix - 1;
    while (*path) {
        if (*path++ != '/' || *path < 'a' || *path > 'z') return false;
        size_t length = strspn(path, "abcdefghijklmnopqrstuvwxyz0123456789_");
        if ((length == 1 && *path == 'c') ||
            (length == 4 && (!memcmp(path, "cuda", 4) || !memcmp(path, "rust", 4)))) return false;
        path += length;
    }
    return true;
}

int main(int argc, char **argv) {
    if (argc < 4 || (strcmp(argv[1], "publish") && strcmp(argv[1], "check")))
        errx(2, "usage: rwkernelcuda <check|publish> <connection> [--arch=gpu/nvidia/...] [-I<directory> ...] /lib/.../_name [--launch=gx,gy,gz,bx,by,bz,shared_bytes] ...");
    const char *architecture = !strncmp(argv[3], "--arch=", 7) ? argv[3] + 7 : NULL;
    int includes = architecture ? 4 : 3;
    int first = includes;
    while (first < argc && !strncmp(argv[first], "-I", 2) && argv[first][2]) ++first;
    if (first == argc) errx(2, "missing /lib/.../_name");
    const RWKernelTarget *target = NULL;
    if (!strcmp(argv[1], "publish")) {
#ifdef KVLANG_CUDA
        target = rwkernel_cuda_target();
        if (!target) errx(1, "no supported CUDA device");
        if (architecture && strcmp(architecture, target->architecture))
            errx(1, "requested %s but CUDA device is %s", architecture, target->architecture);
        architecture = target->architecture;
#else
        errx(1, "publish requires a build with KVLANG_CUDA=ON");
#endif
        if (!mkdtemp(directory)) err(1, "temporary directory");
        snprintf(source_path, sizeof source_path, "%s/source.cu", directory);
        snprintf(binary_path, sizeof binary_path, "%s/kernel.cubin", directory);
        atexit(clean);
    }
    if (!architecture) architecture = "gpu/nvidia";
    if (!nvidia_architecture(architecture))
        errx(2, "invalid NVIDIA architecture: %s", architecture);
    void *space = kvspaceConnect(argv[2]);
    if (!space) errx(1, "cannot connect to %s", argv[2]);
    kvspace_anchor_t library;
    require(kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_LITERAL, &library), "/lib/");
    for (int index = first; index < argc; ++index) {
        const char *path = argv[index];
        uint32_t launch[7] = {0};
        if (index + 1 < argc && !strncmp(argv[index + 1], "--launch=", 9))
            dimensions(argv[++index] + 9, launch);
        publish(space, &library, path, target, architecture, launch[0] ? launch : NULL, argv + includes, first - includes);
    }
    kvspaceClose(space);
    return 0;
}
