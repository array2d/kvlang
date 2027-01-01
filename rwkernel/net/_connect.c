// def net/_connect(R []char/utf32 #host, R int64 #port) -> (W int64 #connection)
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_connect(HostCall *call) {
    return network_open(call, CONNECTED_SOCKET);
}
