#define _GNU_SOURCE
#include "../rwkernel_slot.h"
#include <deepx_heap_cuda.h>
#include <cuda_runtime_api.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <sys/random.h>
#include <signal.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

enum { ALLOCATION_BYTES = offsetof(deepx_cuda_handle, capacity) };
static const kvspace_bytes_t reclaimer = {"deepx-heap-cuda", sizeof "deepx-heap-cuda" - 1};

typedef struct Publication {
    struct Publication *next;
    deepx_cuda_handle handle;
} Publication;

typedef struct {
    void *space;
    deepx_cuda_exchange *exchange;
    pthread_mutex_t lock;
    Publication *publications;
    uint64_t allocations, released;
    uint64_t bytes, capacity, peak_bytes, peak_capacity;
} Holder;

typedef struct {
    uint64_t bytes;
    uint16_t key_length;
    uint8_t data[8192];
} Request;

typedef struct {
    KVLangDeviceMapping binding;
    deepx_cuda_handle handle;
    deepx_cuda_mapping *mapping;
} LocalMapping;

static int endpoint(const char *connection, bool owner) {
    if (strncmp(connection, "shm://", 6)) return -EINVAL;
    struct stat identity;
    if (stat(connection + 6, &identity)) return -errno;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    int size = snprintf(address.sun_path + 1, sizeof address.sun_path - 1, "kvlang.cuda.%u.%ju.%ju",
                        geteuid(), (uintmax_t)identity.st_dev, (uintmax_t)identity.st_ino);
    socklen_t length = offsetof(struct sockaddr_un, sun_path) + 1 + size;
    int descriptor = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (descriptor < 0) return -errno;
    const struct sockaddr *name = (const struct sockaddr *)&address;
    int result = owner ? bind(descriptor, name, length) : connect(descriptor, name, length);
    if (!result && owner) result = listen(descriptor, 64);
    if (!result) return descriptor;
    int status = -errno;
    close(descriptor);
    return status == -ECONNREFUSED ? -ENOTCONN : status;
}

static int peer(int descriptor) {
    struct ucred credentials;
    socklen_t length = sizeof credentials;
    if (getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &length)) return -errno;
    if (credentials.uid != geteuid()) return -EACCES;
    struct timeval timeout = {.tv_sec = 10};
    return setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ? -errno : 0;
}

static int request(const char *connection, const Request *message, size_t size) {
    size_t length = offsetof(Request, data) + message->key_length + size;
    int descriptor = endpoint(connection, false);
    if (descriptor < 0) return descriptor;
    int status = peer(descriptor);
    if (!status && send(descriptor, message, length, MSG_NOSIGNAL) != (ssize_t)length) status = -EIO;
    if (!status && recv(descriptor, &status, sizeof status, MSG_TRUNC) != sizeof status) status = -EIO;
    close(descriptor);
    return status;
}

int kvlang_cuda_check(const char *connection, const char *key) {
    Request message = {0};
    uint64_t length;
    int status = kvspaceKeyEncode(key, strlen(key), NULL, KVSPACE_TEXT_STRICT, message.data,
                                  KVLANG_PATH_CAPACITY, &length);
    if (status) return status;
    message.key_length = length;
    return request(connection, &message, 0);
}

static int request_allocation(const char *connection, const KVLangDeviceMemory *memory) {
    Request message = {.bytes = memory->bytes, .key_length = memory->key.path.length};
    size_t size = strlen(memory->type) + 1;
    memcpy(message.data, memory->key.encoded, message.key_length);
    memcpy(message.data + message.key_length, memory->type, size);
    return request(connection, &message, size);
}

static kvspace_resource_identity_t identity(const deepx_cuda_handle *handle) {
    return (kvspace_resource_identity_t){reclaimer, {handle, ALLOCATION_BYTES}};
}

static int revoke_publication(Publication *item) {
    return item->handle.length ? deepxCudaRevoke(item->handle.endpoint, item->handle.allocation) : 0;
}

static Publication **publication(Holder *holder, const void *allocation) {
    Publication **link = &holder->publications;
    while (*link && memcmp(&(*link)->handle, allocation, ALLOCATION_BYTES))
        link = &(*link)->next;
    return link;
}

static int check_allocation(Holder *holder, const Request *message) {
    KVLangDeviceSnapshot snapshot;
    kvspace_resource_t resource;
    KVLangSlice type;
    int status = slot_read_resource(holder->space, NULL, message->data, message->key_length,
                                    KVSPACE_KEY_BINARY, &snapshot, &resource, &type);
    if (status) return status;
    if (resource.storage != KVSPACE_STORAGE_DEVICE_MEMORY ||
        resource.identity.reclaimer.length != reclaimer.length ||
        memcmp(resource.identity.reclaimer.data, reclaimer.data, reclaimer.length)) return -EXDEV;
    if (resource.identity.allocation.length != ALLOCATION_BYTES ||
        resource.descriptor.length != sizeof(deepx_cuda_handle)) return -EBADMSG;
    pthread_mutex_lock(&holder->lock);
    Publication *item = *publication(holder, resource.identity.allocation.data);
    status = item && !memcmp(&item->handle, resource.descriptor.data, sizeof item->handle) ? 0 : -EIDRM;
    pthread_mutex_unlock(&holder->lock);
    return status;
}

static int release_allocation(void *context, const kvspace_resource_identity_t *resource) {
    Holder *holder = context;
    if (resource->allocation.length != ALLOCATION_BYTES) return -EBADMSG;
    pthread_mutex_lock(&holder->lock);
    Publication **link = publication(holder, resource->allocation.data);
    int status = 0;
    if (*link) {
        Publication *item = *link;
        status = revoke_publication(item);
        if (!status) {
            *link = item->next;
            holder->released++;
            holder->bytes -= item->handle.length;
            holder->capacity -= item->handle.capacity;
            free(item);
        }
    }
    pthread_mutex_unlock(&holder->lock);
    return status;
}

static int export_memory(Holder *holder, uint64_t bytes, deepx_cuda_handle *handle) {
    if (!bytes)
        return getrandom(handle->allocation, sizeof handle->allocation, 0) == sizeof handle->allocation ? 0 : -EIO;
    deepx_cuda_mapping *mapping;
    int status = deepxCudaAllocate(bytes, &mapping);
    if (status) return status;
    status = deepxCudaExport(&holder->exchange, mapping, handle);
    int closed = deepxCudaClose(mapping);
    return status ? status : closed;
}

static int process_request(Holder *holder, const Request *message, size_t length) {
    size_t size = message->key_length;
    if (!size || size > length) return -EBADMSG;
    if (size == length) return check_allocation(holder, message);
    if (message->data[length - 1]) return -EBADMSG;
    KVLangSlice type = {message->data + size, length - size - 1};
    CompactShape shape;
    int status = compact_shape(type, NULL, 0, NULL, &shape);
    if (status || shape.bytes != message->bytes) return -EINVAL;
    Publication *item = calloc(1, sizeof *item);
    if (!item) return -ENOMEM;
    status = export_memory(holder, shape.bytes, &item->handle);
    if (!status) {
        uint8_t attributes[type.length + 3];
        attributes[0] = KVLANG_XVALUE_ATTR_TAG_LANGTYPE;
        attributes[1] = type.length;
        attributes[2] = type.length >> 8;
        memcpy(attributes + 3, type.data, type.length);
        kvspace_resource_t resource = {
            .identity = identity(&item->handle),
            .descriptor = {&item->handle, sizeof item->handle},
            .attributes = {attributes, sizeof attributes},
            .storage = KVSPACE_STORAGE_DEVICE_MEMORY
        };
        pthread_mutex_lock(&holder->lock);
        status = kvspaceBindResource(holder->space, message->data, size, NULL, KVSPACE_KEY_BINARY, &resource, NULL);
        if (!status) {
            item->next = holder->publications;
            holder->publications = item;
            holder->allocations++;
            holder->bytes += item->handle.length;
            holder->capacity += item->handle.capacity;
            if (holder->peak_bytes < holder->bytes) holder->peak_bytes = holder->bytes;
            if (holder->peak_capacity < holder->capacity) holder->peak_capacity = holder->capacity;
        }
        pthread_mutex_unlock(&holder->lock);
    }
    if (status) {
        revoke_publication(item);
        free(item);
    }
    return status;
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
                     ? -EBADMSG : process_request(holder, &message, length - offsetof(Request, data));
        }
        send(client, &status, sizeof status, MSG_NOSIGNAL);
        close(client);
    }
}

int kvlang_cuda_holder(const char *connection, bool statistics) {
    sigset_t shutdown;
    sigemptyset(&shutdown);
    sigaddset(&shutdown, SIGINT);
    sigaddset(&shutdown, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &shutdown, NULL)) return -errno;
    signal(SIGHUP, SIG_IGN);
    Holder holder = {.space = kvspaceConnect(connection), .lock = PTHREAD_MUTEX_INITIALIZER};
    if (!holder.space) return -errno;
    int listener = endpoint(connection, true);
    int signals = signalfd(-1, &shutdown, SFD_CLOEXEC);
    int status = listener < 0 ? listener : signals < 0 ? -errno : 0;
    if (!status && cudaFree(NULL) != cudaSuccess) status = -ENODEV;
    if (!status) status = kvspaceRegisterResourceExtension(holder.space, reclaimer, release_allocation, &holder);
    if (!status) {
        printf("holder ready %s\n", connection);
        fflush(stdout);
        status = serve(&holder, listener, signals);
        int stopped = kvspaceUnregisterResourceExtension(holder.space, reclaimer);
        if (!status) status = stopped;
    }
    kvspaceClose(holder.space);
    if (statistics)
        fprintf(stderr, "cuda holder allocations=%" PRIu64 " released=%" PRIu64
                        " peak_tensor_bytes=%" PRIu64 " peak_capacity_bytes=%" PRIu64 "\n",
                holder.allocations, holder.released, holder.peak_bytes, holder.peak_capacity);
    while (holder.publications) {
        Publication *item = holder.publications;
        holder.publications = item->next;
        int released = revoke_publication(item);
        if (!status) status = released;
        free(item);
    }
    pthread_mutex_destroy(&holder.lock);
    int stopped = deepxCudaShutdown(holder.exchange);
    if (listener >= 0) close(listener);
    if (signals >= 0) close(signals);
    return status ? status : stopped;
}

void kvlang_cuda_attach(KVLangRuntime *runtime, KVLangDeviceMemory *memory) {
    *memory = (KVLangDeviceMemory){
        .reclaimer = {reclaimer.data, reclaimer.length},
        .allocation_size = ALLOCATION_BYTES, .descriptor_size = sizeof(deepx_cuda_handle)
    };
    memory->cursor = &memory->snapshots;
    runtime->device_memory = memory;
}

static int unmap(KVLangRuntime *runtime, bool all) {
    KVLangDeviceMapping **link = &runtime->device_memory->mappings;
    int status = 0;
    while (*link) {
        LocalMapping *entry = (LocalMapping *)*link;
        if (!all) {
            kvspace_resource_identity_t resource = identity(&entry->handle);
            kvspace_resource_state_t state;
            int result = kvspaceResourceState(runtime->kvspace, &resource, &state);
            if (result) return result;
            if (state == KVSPACE_RESOURCE_BOUND) {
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
        if (!status) status = request_allocation(connection, memory);
        if (status) return status;
        memory->retired = 0;
        if (!memory->bytes) return 0;
        KVLangSlot slot;
        status = device_snapshot(memory, runtime->kvspace, NULL, memory->key.encoded, length, KVSPACE_KEY_BINARY, &slot);
        if (status) return status;
        memory->descriptor = slot.body.data;
        memory->writable = 1;
        if (cudaGetDevice(&memory->device) != cudaSuccess) return -ENODEV;
    }
    if (cudaSetDevice(memory->device) != cudaSuccess) return -ENODEV;
    LocalMapping *entry = calloc(1, sizeof *entry);
    if (!entry) return -ENOMEM;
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

int kvlang_cuda_detach(KVLangRuntime *runtime) {
    int status = unmap(runtime, true);
    KVLangDeviceSnapshot *snapshot = runtime->device_memory->snapshots;
    while (snapshot) {
        KVLangDeviceSnapshot *next = snapshot->next;
        free(snapshot);
        snapshot = next;
    }
    runtime->device_memory = NULL;
    return status;
}
