// def rwkernel networld/fs/_list([]char/utf32|[]char/utf8 #path) -> (*'[int64]'[]char/utf32 #names)
#include "kvlang_runtime.h"

#include <dirent.h>

static int visible_name(const struct dirent *entry) {
    return strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..");
}

static int rwkernel_networld_fs_list(HostCall *call) {
    struct dirent **names = NULL;
    int count = scandir(call->inputs[0].text, &names, visible_name, alphasort);
    int status = start_group(call->space, call->outputs[0].key, "'[int64]'[]char/utf32", false);
    for (int i = 0; i < count; ++i) {
        char key[4096];
        if (!status)
            status = member_key(key, call->outputs[0].key, "[%d]", i);
        if (!status)
            status = store_text(call->space, key, names[i]->d_name, strlen(names[i]->d_name));
        free(names[i]);
    }
    free(names);
    return status;
}
