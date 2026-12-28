#define _GNU_SOURCE
#include "../rwkernel_slot.h"
#include <deepx_heap_cuda.h>
#include <cuda_runtime_api.h>
#include <poll.h>
#include <signal.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct Publication {
    struct Publication *next;
    deepx_cuda_handle handle;
    uint64_t thread;
    size_t length;
    uint8_t key[];
} Publication;

typedef struct {
    void *space;
    deepx_cuda_exchange *exchange;
    Publication *publications;
} Holder;

typedef struct {
    uint64_t bytes;
    uint64_t completed;
    uint16_t key_length;
    uint8_t retired;
    uint8_t data[8192];
} Request;

typedef struct {
    KVLangDeviceMapping binding;
    deepx_cuda_handle handle;
    deepx_cuda_mapping *mapping;
    size_t length;
    uint8_t key[];
} LocalMapping;

static int endpoint(const char *connection, bool owner, uint64_t identifier) {
    if (strncmp(connection, "shm://", 6)) return -EINVAL;
    struct stat identity;
    if (stat(connection + 6, &identity)) return -errno;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    int size = snprintf(address.sun_path + 1, sizeof address.sun_path - 1, "kvlang.cuda.%u.%ju.%ju.%ju",
                        geteuid(), (uintmax_t)identity.st_dev, (uintmax_t)identity.st_ino, (uintmax_t)identifier);
    socklen_t length = offsetof(struct sockaddr_un, sun_path) + 1 + size;
    int descriptor = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (descriptor < 0) return -errno;
    const struct sockaddr *name = (const struct sockaddr *)&address;
    int result = owner ? bind(descriptor, name, length) : connect(descriptor, name, length);
    if (!result && owner && !identifier) result = listen(descriptor, 64);
    if (!result) return descriptor;
    int status = -errno;
    close(descriptor);
    return status == -ECONNREFUSED ? -ENOTCONN : status;
}

int kvlang_cuda_claim(const char *connection, uint64_t identifier) {
    int descriptor = endpoint(connection, true, identifier);
    return descriptor == -EADDRINUSE ? -EBUSY : descriptor;
}

static int peer(int descriptor) {
    struct ucred credentials;
    socklen_t length = sizeof credentials;
    if (getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &length)) return -errno;
    if (credentials.uid != geteuid()) return -EACCES;
    struct timeval timeout = {.tv_sec = 10};
    return setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ? -errno : 0;
}

static int request(const char *connection, const KVLangDeviceMemory *memory, uint64_t completed) {
    Request message = {.completed = completed};
    size_t length = offsetof(Request, data);
    if (memory) {
        message.bytes = memory->bytes;
        message.retired = memory->retired;
        message.key_length = memory->key.path.length;
        memcpy(message.data, memory->key.encoded, message.key_length);
        size_t size = strlen(memory->type) + 1;
        memcpy(message.data + message.key_length, memory->type, size);
        length += message.key_length + size;
    }
    int descriptor = endpoint(connection, false, 0);
    if (descriptor == -ENOTCONN && !memory) return 0;
    if (descriptor < 0) return descriptor;
    int status = peer(descriptor);
    if (!status && send(descriptor, &message, length, MSG_NOSIGNAL) != (ssize_t)length) status = -EIO;
    if (!status && recv(descriptor, &status, sizeof status, MSG_TRUNC) != sizeof status) status = -EIO;
    close(descriptor);
    return status;
}

static int lookup(void *space, const uint8_t *key, size_t length, const uint8_t **descriptor) {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, key, length, NULL, KVSPACE_KEY_BINARY, &offset);
    if (status) return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    if (kvspaceXvalueHeadStorage(head) != KVSPACE_STORAGE_DEVICE_MEMORY ||
        head->bodylen != sizeof(deepx_cuda_handle)) return -ENOENT;
    *descriptor = wire + KVSPACE_XVALUE_HEAD_LEN;
    return 0;
}

static int bound(void *space, const uint8_t *key, size_t length, const deepx_cuda_handle *handle) {
    const uint8_t *descriptor;
    int status = lookup(space, key, length, &descriptor);
    if (status) return status == -ENOENT ? 0 : status;
    return !memcmp(descriptor, handle, sizeof *handle);
}

static int collect(Holder *holder, uint64_t completed, bool shutdown) {
    Publication **link = &holder->publications;
    while (*link) {
        Publication *item = *link;
        int status = shutdown ? 0 : bound(holder->space, item->key, item->length, &item->handle);
        if (status < 0) return status;
        if (status) {
            if (!completed || item->thread != completed) {
                link = &item->next;
                continue;
            }
            status = kvspaceFree(holder->space, item->key, item->length, NULL, KVSPACE_KEY_BINARY);
            if (status) return status;
        }
        if (item->handle.length) {
            status = deepxCudaRevoke(item->handle.endpoint, item->handle.allocation);
            if (status) return status;
        }
        *link = item->next;
        free(item);
    }
    return 0;
}

static int publish(Holder *holder, const Request *message, size_t length) {
    size_t size = message->key_length;
    if (!size) return length ? -EINVAL : collect(holder, message->completed, false);
    if (size >= length || message->data[length - 1] || message->completed) return -EBADMSG;
    const char *type = (const char *)message->data + size;
    CompactShape shape;
    int status = compact_shape((KVLangSlice){message->data + size, length - size - 1}, NULL, 0, NULL, &shape);
    if (status || shape.bytes != message->bytes) return -EINVAL;
    uint64_t count;
    status = kvspaceKeyDecode(message->data, size, NULL, KVSPACE_KEY_BINARY, NULL, 0, &count);
    if (status || !count) return -EBADMSG;
    kvspace_segment_t segments[count];
    status = kvspaceKeyDecode(message->data, size, NULL, KVSPACE_KEY_BINARY, segments, count, &count);
    if (status) return status;
    uint64_t offset;
    status = kvspaceResolveOffset(holder->space, message->data, size, NULL, KVSPACE_KEY_BINARY, &offset);
    if (status != -ENOENT) return status ? status : -EEXIST;
    status = message->retired ? collect(holder, 0, false) : 0;
    if (status) return status;
    Publication *item = calloc(1, sizeof *item + size);
    if (!item) return -ENOMEM;
    if (count >= 3 && segments[0].type == KVSPACE_STRING && segments[0].length == 7 &&
        !memcmp(segments[0].data, "vthread", 7) && segments[1].type == KVSPACE_UINT64)
        memcpy(&item->thread, segments[1].data, sizeof item->thread);
    item->length = size;
    memcpy(item->key, message->data, size);
    if (shape.bytes) {
        deepx_cuda_mapping *mapping;
        status = deepxCudaAllocate(shape.bytes, &mapping);
        if (!status) {
            status = deepxCudaExport(&holder->exchange, mapping, &item->handle);
            int closed = deepxCudaClose(mapping);
            if (!status) status = closed;
        }
    }
    if (!status) {
        uint8_t *wire = kvlangXvalueNewKey(holder->space, item->key, size, NULL, KVSPACE_KEY_BINARY,
                                           (const uint8_t *)&item->handle, sizeof item->handle, type);
        status = wire ? kvspaceXvalueHeadSetStorage((kvspaceXvalueHead *)wire, KVSPACE_STORAGE_DEVICE_MEMORY) : -ENOMEM;
    }
    if (status) {
        if (item->handle.length) deepxCudaRevoke(item->handle.endpoint, item->handle.allocation);
        free(item);
        return status;
    }
    item->next = holder->publications;
    holder->publications = item;
    return 0;
}

static int serve(Holder *holder, int listener, int signals) {
    struct pollfd events[] = {{signals, POLLIN, 0}, {listener, POLLIN, 0}};
    for (;;) {
        if (poll(events, 2, -1) < 0) return -errno;
        if (events[0].revents) return 0;
        int client = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (client < 0) return -errno;
        int status = peer(client);
        if (!status) {
            Request message;
            ssize_t length = recv(client, &message, sizeof message, MSG_TRUNC);
            status = length < (ssize_t)offsetof(Request, data) ||
                     length > (ssize_t)(offsetof(Request, data) + sizeof message.data)
                     ? -EBADMSG : publish(holder, &message, length - offsetof(Request, data));
        }
        send(client, &status, sizeof status, MSG_NOSIGNAL);
        close(client);
    }
}

int kvlang_cuda_holder(const char *connection) {
    sigset_t shutdown;
    sigemptyset(&shutdown);
    sigaddset(&shutdown, SIGINT);
    sigaddset(&shutdown, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &shutdown, NULL)) return -errno;
    signal(SIGHUP, SIG_IGN);
    Holder holder = {.space = kvspaceConnect(connection)};
    if (!holder.space) return -errno;
    int listener = endpoint(connection, true, 0);
    int signals = signalfd(-1, &shutdown, SFD_CLOEXEC);
    int status = listener < 0 ? listener : signals < 0 ? -errno : 0;
    if (!status && cudaFree(NULL) != cudaSuccess) status = -ENODEV;
    if (!status) {
        printf("holder ready %s\n", connection);
        fflush(stdout);
        status = serve(&holder, listener, signals);
    }
    if (listener >= 0) close(listener);
    if (signals >= 0) close(signals);
    int released = collect(&holder, 0, true);
    int stopped = deepxCudaShutdown(holder.exchange);
    kvspaceClose(holder.space);
    return status ? status : released ? released : stopped;
}

void kvlang_cuda_attach(KVLangRuntime *runtime, KVLangDeviceMemory *memory) {
    *memory = (KVLangDeviceMemory){.descriptor_size = sizeof(deepx_cuda_handle), .retired = 1};
    runtime->device_memory = memory;
}

static int unmap(KVLangRuntime *runtime, bool all) {
    KVLangDeviceMapping **link = &runtime->device_memory->mappings;
    int status = 0;
    while (*link) {
        LocalMapping *entry = (LocalMapping *)*link;
        if (!all) {
            int live = entry->length ? bound(runtime->kvspace, entry->key, entry->length, &entry->handle) : 1;
            if (live < 0) return live;
            if (live) {
                link = &entry->binding.next;
                continue;
            }
        }
        *link = entry->binding.next;
        int closed = deepxCudaClose(entry->mapping);
        if (!status) status = closed;
        free(entry);
    }
    return status;
}

int kvlang_cuda_service(KVLangRuntime *runtime, const char *connection) {
    KVLangDeviceMemory *memory = runtime->device_memory;
    size_t length = memory->descriptor ? 0 : memory->key.path.length;
    if (length) {
        int status = memory->retired ? unmap(runtime, false) : 0;
        if (!status) status = request(connection, memory, 0);
        if (status) return status;
        memory->retired = 0;
        if (!memory->bytes) return 0;
        status = lookup(runtime->kvspace, memory->key.encoded, length, &memory->descriptor);
        if (status) return status;
        memory->writable = 1;
        if (cudaGetDevice(&memory->device) != cudaSuccess) return -ENODEV;
    }
    if (cudaSetDevice(memory->device) != cudaSuccess) return -ENODEV;
    LocalMapping *entry = calloc(1, sizeof *entry + length);
    if (!entry) return -ENOMEM;
    entry->length = length;
    memcpy(entry->key, memory->key.encoded, length);
    memcpy(&entry->handle, memory->descriptor, sizeof entry->handle);
    int status = -EBADMSG;
    if (entry->handle.length == memory->bytes)
        status = memory->writable ? deepxCudaOpen(&entry->handle, &entry->mapping)
                                  : deepxCudaOpenReadOnly(&entry->handle, &entry->mapping);
    if (status) {
        free(entry);
        return status == -ESTALE ? -EIDRM : status;
    }
    entry->binding = (KVLangDeviceMapping){memory->mappings, (const uint8_t *)&entry->handle,
                                           entry->mapping->address, entry->mapping->length,
                                           memory->device, memory->writable};
    memory->mappings = &entry->binding;
    return 0;
}

int kvlang_cuda_detach(KVLangRuntime *runtime, const char *connection, uint64_t completed) {
    bool retired = runtime->device_memory->retired && runtime->device_memory->mappings;
    int status = unmap(runtime, true);
    runtime->device_memory = NULL;
    if (completed || retired) {
        int released = request(connection, NULL, completed);
        if (!status) status = released;
    }
    return status;
}
