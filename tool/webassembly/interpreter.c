#include "vthread.h"
#include "launch.h"
#include "host_call.h"
#include "host_dispatch.h"

extern KVLangRuntime browser_runtime;
uint8_t *browser_value(const uint8_t *path, uint32_t length);

const RWKernelTarget rwkernel_native = {.architecture = RWKERNEL_CPU_ARCHITECTURE, .language = "c"};

__attribute__((export_name("run")))
uint64_t run(const char *entry) {
    uint64_t identifier;
    if (entry) {
        int status = createvthread(&browser_runtime, entry, NULL, 0, 0, &identifier);
        if (status) {
            fprintf(stderr, "cannot run /lib/%s: %d", entry, status);
            return 0;
        }
        return identifier;
    }
    const char key[] = "/vthread/‥nextvid";
    uint64_t *counter = (uint64_t *)browser_value((const uint8_t *)key, sizeof key - 1);
    if (reservevthread(browser_runtime.kvspace, counter, &identifier) || setvthreadstatus(browser_runtime.kvspace, identifier, "running"))
        __builtin_trap();
    return identifier;
}

__attribute__((export_name("pause")))
int browser_pause(uint64_t identifier) {
    int status = setvthreadstatus(browser_runtime.kvspace, identifier, "paused");
    return status ? status : yieldvthread(&browser_runtime, identifier);
}

__attribute__((export_name("resume")))
int browser_resume(uint64_t identifier) {
    int status = claimvthread(&browser_runtime, identifier);
    return status ? status : setvthreadstatus(browser_runtime.kvspace, identifier, "running");
}

__attribute__((export_name("fail")))
int browser_fail(uint64_t identifier) {
    return setvthreadstatus(browser_runtime.kvspace, identifier, "error");
}

__attribute__((export_name("advance")))
int advance(uint64_t identifier, unsigned instructions) {
    int status = 0;
    while (!status && instructions--) {
        status = stepvthread(&browser_runtime, identifier);
        if (status == KVLANG_HOST) {
            status = service(&browser_runtime, (HostCall){.space = browser_runtime.kvspace, .identifier = identifier});
        }
    }
    if (status < 0) {
        char path[KVLANG_PATH_CAPACITY];
        if (!vthreaderrorlocation(&browser_runtime, identifier, path)) fprintf(stderr, "%s ", path);
        fprintf(stderr, "runtimec3: %d", status);
    }
    return status;
}

int initialize_library(const char *entry) {
    uint64_t identifier = run(entry);
    if (!identifier) return -EINVAL;
    int status = advance(identifier, 100000);
    int result = destroyvthread(&browser_runtime, identifier);
    return result ? result : status;
}
