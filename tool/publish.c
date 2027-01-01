#include "launch.h"
#include <kvlang/layout.h>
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
    require(kvspaceResolveOffset(space, name, strlen(name), anchor, KVSPACE_TEXT_STRICT, &offset), name);
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    KVLangSlice actual;
    actual.length = kvlangXvalueAttrLangtype(wire, &actual.data);
    if (!slot_is(actual, type) || !head->bodylen) errx(1, "%s: expected nonempty %s", name, type);
    return (KVLangSlice){wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen};
}

static int64_t source_time(void *space, const kvspace_anchor_t *source) {
    KVLangSlice value = read_key(space, source, "‥ctime", "int64");
    int64_t created;
    if (value.length != sizeof created) errx(1, "invalid source time");
    memcpy(&created, value.data, sizeof created);
    if (created <= 0) errx(1, "missing source time");
    return created;
}

static void check_dependencies(void *space, const Source *sources) {
    for (const Source *source = sources; source; source = source->next)
        if (source_time(space, &source->directory) != source->ctime)
            errx(1, "/lib/%s: stale rwfunc dependency", source->name);
}

static Source *dependency(const char *path, const Source *dependencies, size_t *bytes) {
    const char *mark = strrchr(path, '@');
    if (strncmp(path, "/lib/", 5) || !mark || mark <= path + 5 || mark[-1] == '/' ||
        strstr(path, "//") || !mark[1] || mark[1 + strspn(mark + 1, "0123456789")])
        errx(2, "expected --depends=/lib/.../name@ctime, got %s", path);
    size_t length = mark - (path + 5);
    if (length + 1 >= KVLANG_PATH_CAPACITY) errx(2, "dependency path too long");
    for (const Source *other = dependencies; other; other = other->next)
        if (strlen(other->name) == length && !memcmp(other->name, path + 5, length))
            errx(2, "/lib/%s: duplicate rwfunc dependency", other->name);
    *bytes += sizeof(int64_t) + length + 1;
    if (*bytes > UINT16_MAX) errx(2, "too many source dependencies");
    Source *source = calloc(1, sizeof *source + length + 2);
    if (!source) err(1, "dependency");
    errno = 0;
    source->ctime = strtoll(mark + 1, NULL, 10);
    if (errno || !source->ctime) errx(2, "%s: invalid ctime", path);
    memcpy(source->name, path + 5, length);
    return source;
}

static void bind_dependencies(void *space, const kvspace_anchor_t *library, Source *dependencies) {
    for (Source *source = dependencies; source; source = source->next) {
        size_t length = strlen(source->name);
        source->name[length] = '/';
        require(kvspaceAnchorOf(space, source->name, length + 1, library, KVSPACE_TEXT_STRICT, &source->directory), source->name);
        source->name[length] = 0;
        read_key(space, &source->directory, ".src", "[]char/utf8");
    }
    check_dependencies(space, dependencies);
}

static RWKernel *signature(void *space, const kvspace_anchor_t *library, const char *name, bool explicit_launch,
                           const Source *owner) {
    KVLangSlice header = owner ? read_key(space, &owner->directory, ".text/@[2]int32:0,0", "rwfunc")
                               : read_key(space, library, name, "def rwkernel");
    if (header.length != 5 || header.data[4]) errx(1, "%s: expected a fixed CUDA signature", name);
    uint16_t reads = header.data[0] | header.data[1] << 8;
    uint16_t writes = header.data[2] | header.data[3] << 8;
    unsigned count = reads + writes;
    if (!writes || count > UINT16_MAX - 5) errx(1, "%s: invalid CUDA signature", name);
    RWKernel *kernel = calloc(1, sizeof *kernel + 5 + count);
    if (!kernel) err(1, "CUDA program");
    kernel->name = name;
    kernel->pointer_parameters = owner != NULL;
    kernel->read_count = reads;
    kernel->write_count = writes;
    char root[KVLANG_PATH_CAPACITY];
    int length = snprintf(root, sizeof root, "%s/", owner ? owner->name : name);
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
    if (explicit_launch && !arrays) errx(1, "%s: --launch requires an ndarray parameter", name);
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

typedef struct {
    const char *path, *cubin;
    RWKernel *kernel;
    kvspace_anchor_t definition, implementation;
    char binding[RWKERNEL_BINDING_CAPACITY], key[KVLANG_PATH_CAPACITY];
    int64_t created;
    size_t source_bytes;
    uint32_t launch[7];
    uint8_t *image;
} Publication;

static uint8_t *read_image(const RWKernelTarget *target, const Publication *program, const Source *dependencies) {
    const RWKernel *kernel = program->kernel;
    const char *path = program->cubin ? program->cubin : binary_path;
    FILE *file = fopen(path, "rb");
    struct stat information;
    if (!file || (!program->cubin && unlink(path)) || fstat(fileno(file), &information)) err(1, "%s", path);
    if (information.st_size <= 0) errx(1, "empty CUDA image");
    size_t size = information.st_size;
    uint8_t *image = malloc(KVSPACE_XVALUE_HEAD_LEN + size + UINT16_MAX);
    if (!image) err(1, "CUDA image");
    *(kvspaceXvalueHead *)image = (kvspaceXvalueHead){.bodylen = size};
    if (fread(image + KVSPACE_XVALUE_HEAD_LEN, 1, size, file) != size || fclose(file)) err(1, "%s", path);
    char type[32];
    int length = snprintf(type, sizeof type, "[%zu]uint8", size);
    attribute(image, KVLANG_XVALUE_ATTR_TAG_LANGTYPE, type, length);
    attribute(image, RWKERNEL_ATTRIBUTE_ARCHITECTURE, target->architecture, strlen(target->architecture));
    attribute(image, RWKERNEL_ATTRIBUTE_SIGNATURE, kernel + 1, 5 + kernel->read_count + kernel->write_count);
    char owner[program->source_bytes];
    memcpy(owner, &program->created, sizeof program->created);
    strcpy(owner + sizeof program->created, program->binding);
    size_t offset = sizeof program->created + strlen(program->binding) + 1;
    for (const Source *source = dependencies; source; source = source->next) {
        memcpy(owner + offset, &source->ctime, sizeof source->ctime);
        strcpy(owner + offset + sizeof source->ctime, source->name);
        offset += sizeof source->ctime + strlen(source->name) + 1;
    }
    attribute(image, RWKERNEL_ATTRIBUTE_SOURCE_CTIMES, owner, sizeof owner);
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now)) err(1, "clock_gettime");
    int64_t published = now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
    attribute(image, RWKERNEL_ATTRIBUTE_PUBLICATION, &published, sizeof published);
    if (program->launch[0]) attribute(image, RWKERNEL_ATTRIBUTE_CUDA_LAUNCH, program->launch, sizeof program->launch);
    return image;
}

static void inspect(void *space, const kvspace_anchor_t *library, Publication *program,
                    const char *architecture, size_t dependency_bytes, const Source *dependencies) {
    const char *path = program->path;
    const char *symbol = strrchr(path, '/');
    if (strncmp(path, "/lib/", 5) || !symbol || symbol[1] != '_' || !symbol[2] || strstr(path, "//"))
        errx(1, "expected /lib/.../_name, got %s", path);
    const char *name = path + sizeof "/lib/" - 1;
    const Source *owner = program->cubin ? dependencies : NULL;
    if (program->cubin && !owner) errx(2, "%s: --cubin requires --depends=/lib/name@ctime", path);
    if (owner) {
        size_t prefix = symbol + 1 - name;
        if (strncmp(owner->name, name, prefix) || strcmp(owner->name + prefix, symbol + 2))
            errx(1, "%s: expected the compiled entry of %s", path, owner->name);
        for (const Source *source = owner; source; source = source->next) {
            KVLangSlice scope = read_key(space, &source->directory, ".target", "[]char/utf8");
            if (!rwkernel_matches_architecture(architecture, scope.data, scope.length))
                errx(1, "/lib/%s requires %.*s, device is %s", source->name, (int)scope.length, scope.data, architecture);
        }
    }
    RWKernel *kernel = signature(space, library, name, program->launch[0] != 0, owner);
    program->kernel = kernel;
    program->definition = kernel->definition;
    char *binding = program->binding;
    if (owner) {
        strcpy(binding, owner->name);
        program->created = owner->ctime;
        program->source_bytes = dependency_bytes;
    } else {
        uint64_t offset;
        int status = rwkernel_implementation(space, library, name, "cuda", architecture, binding, &offset);
        if (status == -ENOENT) errx(1, "%s: no CUDA implementation for %s", path, architecture);
        require(status, path);
        char implementation[RWKERNEL_BINDING_CAPACITY + 1];
        int length = snprintf(implementation, sizeof implementation, "%s/", binding);
        require(kvspaceAnchorOf(space, implementation, length, library, KVSPACE_TEXT_STRICT, &program->implementation), binding);
        program->created = source_time(space, &program->implementation);
        if (!slot_is(read_key(space, &program->implementation, "compiler", "[]char/utf8"), "nvcc") ||
            !slot_is(read_key(space, &program->implementation, "target", "[]char/utf8"), "compute"))
            errx(1, "%s: expected a CUDA compute implementation for nvcc", path);
        const char *source_directory = binding + strlen(name) + sizeof "/.implementation/" - 1;
        length = snprintf(program->key, sizeof program->key, ".src/%s/%s.cu", source_directory, symbol + 2);
        if (length >= (int)sizeof program->key) errx(1, "%s: source path too long", path);
        read_key(space, &program->definition, program->key, "[]char/utf8");
        program->source_bytes = sizeof program->created + strlen(binding) + 1 + dependency_bytes;
    }
    const size_t header = sizeof(uint8_t) + sizeof(uint16_t);
    size_t attributes = 5 * header + snprintf(NULL, 0, "[%zu]uint8", SIZE_MAX) + strlen(architecture) +
                        5 + kernel->read_count + kernel->write_count + program->source_bytes + sizeof(int64_t);
    if (program->launch[0]) attributes += header + sizeof program->launch;
    if (attributes > UINT16_MAX) errx(2, "%s: source dependencies exceed attribute capacity", path);
}

static void build(void *space, Publication *program, const RWKernelTarget *target,
                  char **includes, int include_count, const Source *dependencies) {
    if (!program->cubin)
        compile(read_key(space, &program->definition, program->key, "[]char/utf8"), target, includes, include_count);
    program->image = read_image(target, program, program->cubin ? dependencies->next : dependencies);
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)program->image;
    KVLangRuntime runtime = {.kvspace = space};
    require(target->prepare(&runtime, program->kernel, target, program->image, kvspaceXvalueHeadTotalLen(head), true), program->path);
    require(rwkernel_release_page(&runtime.pages), program->path);
}

static void check_binding(void *space, const kvspace_anchor_t *library, const Publication *program, const char *architecture) {
    char binding[RWKERNEL_BINDING_CAPACITY];
    uint64_t offset;
    if (rwkernel_implementation(space, library, program->path + sizeof "/lib/" - 1, "cuda", architecture, binding, &offset) ||
        strcmp(program->binding, binding) || source_time(space, &program->implementation) != program->created)
        errx(1, "%s: source changed while compiling", program->path);
}

static void publish(void *space, const Publication *program, const RWKernelTarget *target) {
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)program->image;
    uint64_t offset;
    require(kvspaceMakeIndex(space, "gpu/", 4, &program->definition, KVSPACE_TEXT_LITERAL), "gpu/");
    require(kvspaceRealloc(space, target->path, strlen(target->path), &program->definition, KVSPACE_TEXT_LITERAL,
                           head->bodylen, head->attrslen, &offset), target->path);
    memcpy(kvspaceXvalueInProcessAddress(space) + offset + KVSPACE_XVALUE_HEAD_LEN,
           program->image + KVSPACE_XVALUE_HEAD_LEN, head->bodylen + head->attrslen);
    if (!kvlangXvalueNewAt(space, ".isa", &program->definition, (const uint8_t *)target->architecture,
                           strlen(target->architecture), "[]char/utf8")) errx(1, "%s: cannot write .isa", program->path);
    printf("%s/%s  %" PRIu64 " bytes\n", program->path, target->path, head->bodylen);
    free(program->image);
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
    const char prefix[] = "gpu/nvidia/sm_";
    if (!strcmp(path, "gpu/nvidia")) return true;
    if (strncmp(path, prefix, sizeof prefix - 1)) return false;
    const char *code = path + sizeof prefix - 1;
    return *code && !code[strspn(code, "0123456789")];
}

int main(int argc, char **argv) {
    if (argc < 4 || (strcmp(argv[1], "publish") && strcmp(argv[1], "check")))
        errx(2, "usage: rwkernelcuda <check|publish> <connection> [--arch=gpu/nvidia/sm_N] [-I<directory> ...] [--depends=/lib/.../name@ctime ...] /lib/.../_name [--cubin=file] [--launch=gx,gy,gz,bx,by,bz,shared_bytes] ...");
    const char *architecture = !strncmp(argv[3], "--arch=", 7) ? argv[3] + 7 : NULL;
    int includes = architecture ? 4 : 3;
    int first = includes;
    while (first < argc && !strncmp(argv[first], "-I", 2) && argv[first][2]) ++first;
    int include_count = first - includes;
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
    void *space;
    LayoutLibrary *layout = kvlangLayoutOpenLibrary(argv[2], &space);
    if (!layout) errx(1, "cannot connect to %s", argv[2]);
    kvspace_anchor_t library;
    require(kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_LITERAL, &library), "/lib/");
    Source *dependencies = NULL, **next = &dependencies;
    size_t dependency_bytes = 0;
    while (first < argc && !strncmp(argv[first], "--depends=", 10)) {
        *next = dependency(argv[first++] + 10, dependencies, &dependency_bytes);
        next = &(*next)->next;
    }
    if (first >= argc) errx(2, "missing /lib/.../_name");
    bind_dependencies(space, &library, dependencies);
    Publication *programs = calloc(argc - first, sizeof *programs);
    if (!programs) err(1, "publication batch");
    int count = 0;
    for (int index = first; index < argc; ++index) {
        Publication *program = &programs[count++];
        program->path = argv[index];
        if (index + 1 < argc && !strncmp(argv[index + 1], "--cubin=", 8)) {
            program->cubin = argv[++index] + 8;
            if (!target || !*program->cubin || include_count || count != 1)
                errx(2, "--cubin requires publishing one compiled rwfunc");
        }
        if (index + 1 < argc && !strncmp(argv[index + 1], "--launch=", 9))
            dimensions(argv[++index] + 9, program->launch);
        if (program->cubin && index + 1 != argc) errx(2, "--cubin requires a single rwfunc");
        inspect(space, &library, program, architecture, dependency_bytes, dependencies);
    }
    if (target) {
        for (int index = 0; index < count; ++index)
            build(space, &programs[index], target, argv + includes, include_count, dependencies);
        check_dependencies(space, dependencies);
        if (programs->cubin) {
            const char *name = programs->path + 5;
            char error[1024], directory[KVLANG_PATH_CAPACITY];
            if (kvlangLayoutPublishDefinition(layout, name, dependencies->name, error, sizeof error)) errx(1, "%s", error);
            int length = snprintf(directory, sizeof directory, "%s/", name);
            if (length >= (int)sizeof directory) errx(1, "name too long");
            require(kvspaceAnchorOf(space, directory, length, &library, KVSPACE_TEXT_STRICT, &programs->definition), name);
        } else {
            for (int index = 0; index < count; ++index)
                check_binding(space, &library, &programs[index], architecture);
        }
        for (int index = 0; index < count; ++index)
            publish(space, &programs[index], target);
    } else {
        for (int index = 0; index < count; ++index) {
            Publication *program = &programs[index];
            RWKernel *kernel = program->kernel;
            printf("%s (%u -> %u) %s\n", program->path, kernel->read_count, kernel->write_count, program->key);
            free(kernel);
        }
    }
    free(programs);
    while (dependencies) {
        Source *source = dependencies;
        dependencies = source->next;
        free(source);
    }
    kvlangLayoutCloseLibrary(layout);
    return 0;
}
