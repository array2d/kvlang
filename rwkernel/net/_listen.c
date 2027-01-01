// def net/_listen(R []char/utf32 #address, R int64 #port) -> (W int64 #listener)
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_listen(HostCall *call) {
    return network_open(call, LISTENING_SOCKET);
}
