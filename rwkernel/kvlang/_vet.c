// def kvlang/_vet(R []char/utf32 #source) -> (W []char/utf32 #result)
#include "kvlang_runtime.h"

extern int kvlangLayoutVet(const char *, char *, uint32_t);

static int rwkernel_kvlang_vet(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    char error[4096];
    const char *result = kvlangLayoutVet(call->inputs[0].text, error, sizeof error) ? error : "ok";
    return put_text(call, result, strlen(result));
}
