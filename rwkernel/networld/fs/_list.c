// def networld/fs/_list([]char/utf32|[]char/utf8 #path) -> ('[int64]'[]char/utf32 #names) on cpu
#include "kvlang_runtime.h"

#include <dirent.h>

static int visible_name(const struct dirent *entry) {
    return strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..");
}

static int rwkernel_networld_fs_list(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    struct dirent **names = NULL;
    int count = scandir(call->inputs[0].text, &names, visible_name, alphasort);
    if (count < 0)
        return -errno;
    kvspace_anchor_t anchor;
    int status = start_group(call->space, (HostKey){.root = call->outputs[0].binding.path}, "'[int64]'[]char/utf32", false, &anchor);
    for (int64_t i = 0; i < count; ++i) {
        if (!status)
            status = store_text(call->space, integer_member(&anchor, &i), names[i]->d_name, strlen(names[i]->d_name));
        free(names[i]);
    }
    free(names);
    return status;
}
