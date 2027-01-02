#include "launch.h"
#include "rwkernel_slot.h"

static void release_kernel(RWKernel *kernel) {
    while (kernel->sources) {
        Source *source = kernel->sources;
        kernel->sources = source->next;
        free(source);
    }
    free(kernel->math);
    free(kernel);
}

int rwkernel_release_page(RWKernelPage **link) {
    RWKernelPage *page = *link;
    *link = page->next;
    while (page->kernels) {
        RWKernel *kernel = page->kernels;
        page->kernels = kernel->next;
        release_kernel(kernel);
    }
    int status = page->target->unload(page);
    free(page);
    return status;
}

typedef struct {
    kvspace_anchor_t definition;
    const RWKernelTarget *target;
    const uint8_t *wire;
} RWKernelImage;

static int selected_architecture(void *space, const kvspace_anchor_t *directory, const char *path, KVLangSlice *architecture) {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, path, strlen(path), directory, KVSPACE_TEXT_LITERAL, &offset);
    if (status) return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const uint8_t *type;
    if (kvlangXvalueAttrLangtype(wire, &type) != 11 || memcmp(type, "[]char/utf8", 11)) return -EBADMSG;
    *architecture = (KVLangSlice){wire + KVSPACE_XVALUE_HEAD_LEN, ((const kvspaceXvalueHead *)wire)->bodylen};
    return 0;
}

static int select_image(void *space, RWKernelImage *image) {
    KVLangSlice architecture;
    int status = selected_architecture(space, &image->definition, ".isa", &architecture);
    if (status) return status == -ENOENT ? -ESTALE : status;
    const RWKernelTarget *target = &rwkernel_native;
#ifdef KVLANG_CUDA
    if (architecture.length >= 4 && !memcmp(architecture.data, "gpu/", 4)) target = rwkernel_cuda_target();
#endif
    if (!target || !slot_is(architecture, target->architecture)) return -ENOEXEC;
    image->target = target;
    uint64_t offset;
    status = kvspaceResolveOffset(space, target->path, strlen(target->path), &image->definition, KVSPACE_TEXT_LITERAL, &offset);
    if (status) return status;
    image->wire = kvspaceXvalueInProcessAddress(space) + offset;
    return 0;
}

static int rwkernel_image(void *space, const kvspace_anchor_t *library, const char *name, bool region, RWKernelImage *image) {
    size_t length = strlen(name);
    char directory[length + 1];
    memcpy(directory, name, length);
    directory[length] = '/';
    int status = kvspaceAnchorOf(space, directory, sizeof directory, library, KVSPACE_TEXT_STRICT, &image->definition);
    if (status) return status;
    if (!region) {
        uint64_t offset;
        status = kvspaceResolveOffset(space, name, length, library, KVSPACE_TEXT_STRICT, &offset);
        if (status) return status;
    }
    return select_image(space, image);
}

static int publication(const RWKernelImage *image, uint64_t total, int64_t *timestamp) {
    const char *target = image->target->architecture;
    const uint8_t *wire = image->wire, *architecture, *published;
    uint16_t architecture_length, length;
    if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_ARCHITECTURE, &architecture, &architecture_length) ||
        kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_PUBLICATION, &published, &length) || length != sizeof *timestamp)
        return -EBADMSG;
    if (architecture_length != strlen(target) || memcmp(architecture, target, architecture_length))
        return -ENOEXEC;
    memcpy(timestamp, published, length);
    return 0;
}

static int check_sources(void *kvspace, const RWKernel *kernel, const RWKernelTarget *target) {
    KVLangSlice parents = kernel->type_parents;
    while (parents.length) {
        const uint8_t *end = parents.data + parents.length;
        const uint8_t *separator = memchr(parents.data, 0, parents.length);
        if (!separator || separator == parents.data) return -EBADMSG;
        const uint8_t *next = memchr(separator + 1, 0, end - (separator + 1));
        if (!next || next == separator + 1) return -EBADMSG;
        uint64_t offset;
        int status = kvspaceResolveOffset(kvspace, parents.data, separator - parents.data, &kernel->library,
                                          KVSPACE_TEXT_STRICT, &offset);
        if (status) return status == -ENOENT ? -ESTALE : status;
        const uint8_t *wire = kvspaceXvalueInProcessAddress(kvspace) + offset;
        KVLangSlice type;
        type.length = kvlangXvalueAttrLangtype(wire, &type.data);
        size_t size = next + 1 - separator;
        if (!slot_is(type, "def langtype") || ((const kvspaceXvalueHead *)wire)->bodylen != size ||
            memcmp(wire + KVSPACE_XVALUE_HEAD_LEN, separator, size)) return -ESTALE;
        parents.data = next + 1;
        parents.length = end - parents.data;
    }
    for (const Source *source = kernel->sources; source; source = source->next) {
        uint64_t offset;
        if (!source->ctime) {
            int status = kvspaceResolveOffset(kvspace, source->name, strlen(source->name),
                                              &source->directory, KVSPACE_TEXT_STRICT, &offset);
            if (status != -ENOENT) return status ? status : -ESTALE;
            continue;
        }
        const char *implementation = strstr(source->name, "/.implementation/");
        if (implementation) {
            size_t length = implementation - source->name;
            char name[length + 1], selected[RWKERNEL_BINDING_CAPACITY];
            memcpy(name, source->name, length);
            name[length] = 0;
            int status = rwkernel_implementation(kvspace, &kernel->library, name, target->language,
                                                  target->architecture, selected, &offset);
            if (status) return status == -ENOENT ? -ENOEXEC : status;
            if (strcmp(selected, source->name)) return -ESTALE;
            if (source != kernel->sources) {
                strcpy(selected + length, "/.isa");
                KVLangSlice architecture;
                status = selected_architecture(kvspace, &kernel->library, selected, &architecture);
                if (!status && !slot_is(architecture, target->architecture)) return -ESTALE;
                if (status && status != -ENOENT) return status;
            }
        } else {
            KVLangSlice scope;
            int status = selected_architecture(kvspace, &source->directory, ".target", &scope);
            if (status == -ENOENT) {
                if (target != &rwkernel_native && !strstr(kernel->sources->name, "/.implementation/")) return -ENOEXEC;
            } else if (status || !rwkernel_matches_architecture(target->architecture, scope.data, scope.length)) {
                return status ? status : -ENOEXEC;
            }
        }
        int status = kvspaceResolveOffset(kvspace, "‥ctime", 8, &source->directory, KVSPACE_TEXT_LITERAL, &offset);
        if (status)
            return status == -ENOENT ? -ESTALE : status;
        const uint8_t *wire = kvspaceXvalueInProcessAddress(kvspace) + offset;
        const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
        const uint8_t *type;
        if (head->bodylen != sizeof(int64_t) || kvlangXvalueAttrLangtype(wire, &type) != 5 ||
            memcmp(type, "int64", 5))
            return -EBADMSG;
        if (memcmp(&source->ctime, wire + KVSPACE_XVALUE_HEAD_LEN, sizeof(int64_t)))
            return -ESTALE;
    }
    return 0;
}

static int bind_sources(void *space, kvspace_anchor_t library, RWKernel *kernel,
                        const RWKernelTarget *target, const uint8_t *record, size_t length) {
    int status;
    const uint8_t *end = record + length;
    const char *name = kernel->name;
    const char *region = strstr(name, "/.region/");
    const char *symbol = strrchr(name, '/');
    symbol = symbol ? symbol + 1 : name;
    size_t package_length = symbol - name;
    size_t owner_length = region ? (size_t)(region - name) : strlen(name);
    Source **next = &kernel->sources;
    uint32_t index = 0;
    while (record < end) {
        if ((size_t)(end - record) <= sizeof(int64_t))
            return -ENOEXEC;
        const uint8_t *function = record + sizeof(int64_t);
        const uint8_t *terminator = memchr(function, 0, end - function);
        if (!terminator || terminator == function)
            return -ENOEXEC;
        size_t size = terminator - function;
        if (!kernel->sources) {
            if (region) {
                if (owner_length != size || memcmp(function, name, size)) return -ENOEXEC;
            } else if (size > owner_length && !memcmp(function, name, owner_length) &&
                       !strncmp((const char *)function + owner_length, "/.implementation/", sizeof "/.implementation/" - 1)) {
                if (target == &rwkernel_native && (terminator + 1 != end || kernel->write_count != 1))
                    return -ENOEXEC;
            } else if ((target == &rwkernel_native && !(kernel->flags & RWKERNEL_BOUND_FRAME)) ||
                       size + 1 != owner_length || memcmp(function, name, package_length) ||
                       memcmp(function + package_length, symbol + 1, size - package_length)) {
                return -ENOEXEC;
            }
        }
        int64_t timestamp;
        memcpy(&timestamp, record, sizeof timestamp);
        kvspace_anchor_t anchor = library;
        if (timestamp) {
            char directory[size + 1];
            memcpy(directory, function, size);
            directory[size] = '/';
            status = kvspaceAnchorOf(space, directory, size + 1, &library, KVSPACE_TEXT_STRICT, &anchor);
            if (status) return status == -ENOENT ? -ESTALE : status;
        } else if (!kernel->sources) return -ENOEXEC;
        Source *source = malloc(sizeof *source + size + 1);
        if (!source) return -ENOMEM;
        source->ctime = timestamp;
        source->index = ++index;
        memcpy(source->name, function, size + 1);
        source->directory = anchor;
        source->next = NULL;
        *next = source;
        next = &source->next;
        record = terminator + 1;
    }
    return kernel->sources ? 0 : -ENOEXEC;
}

static bool matches_owner(const RWKernel *kernel, const char *owner) {
    return !owner || !strcmp(kernel->sources->name, owner);
}

static bool tail_row(const uint8_t *wire, uint64_t total, uint32_t row) {
    const uint8_t *rows;
    uint16_t length;
    if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_TAIL_CALLS, &rows, &length) || length % sizeof row) return false;
    for (size_t offset = 0; offset < length; offset += sizeof row)
        if (!memcmp(rows + offset, &row, sizeof row)) return true;
    return false;
}

static int prepare_code(KVLangRuntime *runtime, RWKernelRequest request, bool load, uint32_t tail, const RWKernel **result) {
    const char *name = request.name;
    const char *symbol = strrchr(name, '/');
    symbol = symbol ? symbol + 1 : name;
    const char *region = strstr(name, "/.region/");
    if (*name == '/' || (!region && (*symbol != '_' || !symbol[1])) ||
        !strcmp(name, "_return") || !strcmp(name, "_goto") || !strcmp(name, "_branch"))
        return request.owner ? -ENOEXEC : -EINVAL;
    if (region && (symbol != region + 9 || !*symbol || strspn(symbol, "0123456789") != strlen(symbol))) return -EINVAL;
    kvspace_anchor_t library;
    if (request.library) library = *request.library;
    else {
        int status = kvspaceAnchorOf(runtime->kvspace, "/lib/", 5, NULL, KVSPACE_TEXT_LITERAL, &library);
        if (status) return status;
    }
    RWKernelImage image = {0};
    int status = rwkernel_image(runtime->kvspace, &library, name, region != NULL, &image);
    if (status) {
        if (!request.owner && !image.target && result && (status == -ENOENT || status == -ESTALE) && (*result = rwkernel_builtin(name)))
            return 0;
        return status;
    }
    if (request.path && strcmp(request.path, image.target->path)) return -ENOEXEC;
    const uint8_t *wire = image.wire;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    const uint64_t total = kvspaceXvalueHeadTotalLen(head);
    if (tail && !tail_row(wire, total, tail)) return -ENOEXEC;
    const size_t code_length = head->bodylen;
    const uint8_t *type, *counts, *sources;
    uint16_t counts_length, sources_length;
    uint16_t type_length = kvlangXvalueAttrLangtype(wire, &type);
    char expected[32];
    int length = snprintf(expected, sizeof expected, "[%zu]uint8", code_length);
    if (!code_length || type_length != length || memcmp(type, expected, type_length) ||
        kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_SIGNATURE, &counts, &counts_length) ||
        kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_SOURCE_CTIMES, &sources, &sources_length))
        return -EBADMSG;

    int64_t timestamp;
    status = publication(&image, total, &timestamp);
    if (status) return status;
    if (counts_length < 5 || (counts[4] & ~(RWKERNEL_CAN_FAIL | RWKERNEL_BOUND_FRAME | RWKERNEL_RECURSIVE)) || !(counts[2] | counts[3]) ||
        counts_length != 5 + (counts[0] | counts[1] << 8) + (counts[2] | counts[3] << 8))
        return -ENOEXEC;

    const uint8_t *bindings;
    uint16_t binding_length = 0;
    bool has_bindings = !kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_REGION_BINDINGS, &bindings, &binding_length);
    if (has_bindings != (region != NULL)) return -ENOEXEC;
    if (region && (!(counts[4] & RWKERNEL_BOUND_FRAME) || binding_length < 6)) return -EBADMSG;
    size_t name_size = strlen(name) + 1;
    const uint8_t *parents;
    uint16_t parent_length;
    kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_TYPE_PARENTS, &parents, &parent_length);
    const uint8_t *exact;
    uint16_t exact_length;
    kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_EXACT_INPUTS, &exact, &exact_length);
    if (exact_length && exact_length != (counts[0] | counts[1] << 8)) return -EBADMSG;
    RWKernel *kernel = calloc(1, sizeof *kernel + name_size + counts_length - 5 + binding_length + parent_length + exact_length);
    if (!kernel)
        return -ENOMEM;
    kernel->name = strcpy((char *)(kernel + 1), name);
    kernel->library = library;
    kernel->definition = image.definition;
    kernel->publication = timestamp;
    kernel->read_count = counts[0] | (counts[1] << 8);
    kernel->write_count = counts[2] | (counts[3] << 8);
    kernel->flags = counts[4];
    uint8_t *signature = (uint8_t *)(kernel + 1) + name_size;
    kernel->signature = memcpy(signature, counts + 5, counts_length - 5);
    if (region) {
        kernel->region_bindings.data = memcpy(signature + counts_length - 5, bindings, binding_length);
        kernel->region_bindings.length = binding_length;
        memcpy(&kernel->recovery, bindings + 4, sizeof kernel->recovery);
    }
    if (parent_length) {
        kernel->type_parents.data = memcpy(signature + counts_length - 5 + binding_length, parents, parent_length);
        kernel->type_parents.length = parent_length;
    }
    if (exact_length)
        kernel->exact_inputs = memcpy(signature + counts_length - 5 + binding_length + parent_length, exact, exact_length);
    status = bind_sources(runtime->kvspace, library, kernel, image.target, sources, sources_length);
    if (!status && !matches_owner(kernel, request.owner)) status = -ENOEXEC;
    if (!status) status = check_sources(runtime->kvspace, kernel, image.target);
    if (!status && !region && (image.target != &rwkernel_native || (kernel->flags & RWKERNEL_BOUND_FRAME)))
        status = kvspaceAnchorOf(runtime->kvspace, ".param/", 7, &kernel->definition, KVSPACE_TEXT_LITERAL, &kernel->parameters);
    if (!status) status = image.target->prepare(runtime, kernel, image.target, wire, total, load);
    if (status || !load) {
        release_kernel(kernel);
        return status;
    }
    if (result)
        *result = kernel;
    return 0;
}

static int check_entry(void *space, const RWKernel *kernel) {
    RWKernelImage image = {.definition = kernel->definition};
    int status = select_image(space, &image);
    if (status) return status;
    if (image.target != kernel->page->target) return -ESTALE;
    int64_t timestamp;
    status = publication(&image, kvspaceXvalueHeadTotalLen((const kvspaceXvalueHead *)image.wire), &timestamp);
    if (status) return status;
    if (timestamp != kernel->publication) return -ESTALE;
    return check_sources(space, kernel, image.target);
}

static int bind_kernel(KVLangRuntime *runtime, RWKernelRequest request, const RWKernel **result) {
    for (RWKernelPage **page = &runtime->pages; *page; page = &(*page)->next) {
        RWKernel **link = &(*page)->kernels;
        while (*link && strcmp((*link)->name, request.name))
            link = &(*link)->next;
        RWKernel *kernel = *link;
        if (!kernel)
            continue;
        int status = check_entry(runtime->kvspace, kernel);
        if (!status) {
            if (!matches_owner(kernel, request.owner) || (request.path && strcmp(request.path, kernel->page->target->path)))
                return -ENOEXEC;
            if (!result)
                return -EEXIST;
            *result = kernel;
            return 0;
        }
        *link = kernel->next;
        release_kernel(kernel);
        if (!(*page)->kernels)
            rwkernel_release_page(page);
        if (status != -ESTALE)
            return status;
        break;
    }
    return prepare_code(runtime, request, true, 0, result);
}

static int acquire(KVLangRuntime *runtime) {
    return __atomic_exchange_n(&runtime->active, 1, __ATOMIC_ACQUIRE);
}

int rwkernel_acquire(KVLangRuntime *runtime, RWKernelRequest request, const RWKernel **result) {
    if (acquire(runtime)) return -EBUSY;
    int status = bind_kernel(runtime, request, result);
    return status ? rwkernel_release(runtime, status) : 0;
}

int rwkernel_release(KVLangRuntime *runtime, int status) {
    __atomic_store_n(&runtime->active, 0, __ATOMIC_RELEASE);
    return status;
}

int checkrwkernel(KVLangRuntime *runtime, const char *name) {
    return prepare_code(runtime, (RWKernelRequest){.name = name}, false, 0, NULL);
}

bool rwkernel_tail_call(KVLangRuntime *runtime, RWKernelRequest request, uint32_t row) {
    return !prepare_code(runtime, request, false, row, NULL);
}

int loadrwkernel(KVLangRuntime *runtime, const char *artifact) {
    if (strncmp(artifact, "/lib/", 5)) return -EINVAL;
    const char *start = artifact + 5;
    const char *end = strrchr(start, '/');
    if (!end || !end[1]) return -EINVAL;
    while (end > start && end[-1] != '/') --end;
    if (end <= start + 1) return -EINVAL;
    char name[end - start];
    memcpy(name, start, sizeof name - 1);
    name[sizeof name - 1] = 0;
    if (acquire(runtime)) return -EBUSY;
    return rwkernel_release(runtime, bind_kernel(runtime, (RWKernelRequest){.name = name, .path = end}, NULL));
}

int unloadrwkernels(KVLangRuntime *runtime) {
    if (acquire(runtime)) return -EBUSY;
    int status = 0;
    while (runtime->pages) {
        int result = rwkernel_release_page(&runtime->pages);
        if (!status) status = result;
    }
    return rwkernel_release(runtime, status);
}

static int launch(KVLangRuntime *runtime, const char *name,
                  const uint64_t *reads, uint16_t read_count,
                  uint64_t *writes, uint16_t write_count, size_t rows, uint8_t *types,
                  const KVLangBindings *bindings) {
    if (!rows || (read_count && !reads) || (write_count && !writes))
        return -EINVAL;
    size_t width = read_count > write_count ? read_count : write_count;
    if (width && rows > SIZE_MAX / sizeof(uint64_t) / width)
        return -EOVERFLOW;
    if (rows > 1 && read_count) {
        uintptr_t input = (uintptr_t)reads, output = (uintptr_t)writes;
        if (input <= output ? output - input < rows * read_count * sizeof *reads
                            : input - output < rows * write_count * sizeof *writes)
            return -EINVAL;
    }
    const RWKernel *kernel;
    int status = rwkernel_acquire(runtime, (RWKernelRequest){.name = name}, &kernel);
    if (status) return status;
    if (kernel->read_count != read_count || kernel->write_count != write_count)
        return rwkernel_release(runtime, -EINVAL);
    return rwkernel_release(runtime, rwkernel_dispatch(runtime, kernel, reads, writes, rows, types, bindings));
}

int rwkernel_dispatch(KVLangRuntime *runtime, const RWKernel *kernel, const uint64_t *reads,
                      uint64_t *writes, size_t rows, uint8_t *types, const KVLangBindings *bindings) {
    uint16_t read_count = kernel->read_count, write_count = kernel->write_count;
    int status;
    if (kernel->digest) {
        status = bindings && bindings->implementation
                   ? match_implementation(bindings->implementation, kernel->digest)
                   : check_implementation(runtime->kvspace, kernel->name, kernel->digest, true);
        if (status) return status;
    }
    if (bindings && kernel->recovery != bindings->recovery) return -EINVAL;
    bool report = kernel->flags & RWKERNEL_BOUND_FRAME;
    for (int index = 0; index < read_count; ++index) {
        uint8_t allowed = kernel->signature[index];
        if (report && (allowed & RWKERNEL_OPTIONAL)) {
            if (types && types[index] == RWKERNEL_UNBOUND) continue;
            allowed &= ~RWKERNEL_OPTIONAL;
        }
        if (rwkernel_read_view(allowed)) {
            if (!types || !bindings || !bindings->frame || allowed != types[index] ||
                (!rwkernel_measurement(allowed) && !reads[index]))
                return -EINVAL;
        } else if (types) {
            if (types[index] == RWKERNEL_XVALUE && (!bindings || !bindings->frame)) return -EINVAL;
            if (allowed == RWKERNEL_ISNULLPTR) allowed = RWKERNEL_BOOL;
            if (!rwkernel_accepts(allowed, types[index], reads[index]))
                return -EINVAL;
        }
    }
    for (int index = 0; index < write_count; ++index) {
        uint8_t output = kernel->signature[read_count + index];
        uint8_t binding = report ? output & ~RWKERNEL_OPTIONAL : output;
        if (binding == RWKERNEL_INPLACE_ARRAY || binding == RWKERNEL_WRITE_ARRAY ||
            binding == RWKERNEL_WRITE_TEXT || rwkernel_group_binding(binding)) {
            if (!types || !bindings || !bindings->frame) return -EINVAL;
            uint8_t *tag = types + read_count + index;
            if (rwkernel_group_binding(binding)) {
                if (bindings->bind) return -EINVAL;
                if ((output & RWKERNEL_OPTIONAL) && *tag == RWKERNEL_UNBOUND) continue;
                if (*tag != binding || !writes[index]) return -EINVAL;
            } else if (bindings->bind) {
                status = bindings->bind(bindings->frame, index + 1, output, tag, writes + index);
                if (status) return status;
            } else if (!writes[index]) {
                if (*tag != RWKERNEL_UNINITIALIZED && !(*tag == RWKERNEL_UNBOUND && (output & RWKERNEL_OPTIONAL)))
                    return -EINVAL;
            } else if (*tag != output) {
                return -EINVAL;
            }
            continue;
        }
        if (!report || !types || (bindings && !bindings->bind)) continue;
        uint8_t *tag = types + read_count + index;
        if (!bindings && (output & RWKERNEL_OPTIONAL) && *tag == RWKERNEL_UNBOUND) continue;
        *tag = 0;
        if (bindings && bindings->bind && (output & (RWKERNEL_INPLACE_SCALAR | RWKERNEL_OPTIONAL))) {
            status = bindings->bind(bindings->frame, index + 1, output, tag, writes + index);
            if (status) return status;
        }
    }
    status = kernel->page
        ? kernel->page->target->execute(runtime, kernel, reads, writes, rows, types, bindings)
        : rwkernel_execute_builtin(kernel, reads, writes, rows, types);
    if (types && !status && !report) {
        for (size_t i = read_count; i < (size_t)read_count + write_count; ++i) {
            uint8_t type = kernel->signature[i];
            if (!rwkernel_array_parameter(type) && !(type & (type - 1)))
                types[i] = type;
        }
    }
    return status;
}

int launchrwkernelbound(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, uint8_t *types,
                        const KVLangBindings *bindings) {
    if (!types)
        return -EINVAL;
    return launch(runtime, name, reads, read_count, writes, write_count, 1, types, bindings);
}

int launchrwkerneltyped(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, uint8_t *types) {
    return launchrwkernelbound(runtime, name, reads, read_count, writes, write_count, types, NULL);
}

int launchrwkernelbatch(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, size_t rows) {
    return launch(runtime, name, reads, read_count, writes, write_count, rows, NULL, NULL);
}

int launchrwkernel(KVLangRuntime *runtime, const char *name,
                   const uint64_t *reads, uint16_t read_count,
                   uint64_t *writes, uint16_t write_count) {
    return launchrwkernelbatch(runtime, name, reads, read_count, writes, write_count, 1);
}
