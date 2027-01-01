// def net/_lookup(R []char/utf32 #host) -> (W '[int64]'[]char/utf32 #addresses)
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_lookup(HostCall *call) {
    if (!valid_c_strings(call, 1) || !call->inputs[0].length) return -EINVAL;
    struct addrinfo *addresses, hints = {.ai_socktype = SOCK_STREAM};
    if (getaddrinfo(call->inputs[0].text, NULL, &hints, &addresses)) return -EADDRNOTAVAIL;
    kvspace_anchor_t anchor;
    int status = start_group(call->space, (HostKey){.root = call->outputs[0].binding.path},
                             "'[int64]'[]char/utf32", false, &anchor);
    int64_t index = 0;
    for (struct addrinfo *entry = addresses; !status && entry; entry = entry->ai_next) {
        char name[NI_MAXHOST];
        int64_t port;
        status = network_address(entry->ai_addr, entry->ai_addrlen, name, &port);
        if (!status) status = store_text(call->space, integer_member(&anchor, &index), name, strlen(name));
        ++index;
    }
    freeaddrinfo(addresses);
    return status;
}
