// def net/_release(R int64 #handle) -> ()
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_release(HostCall *call) {
    NetworkSocket **position = network_position(call);
    return position ? network_release(position) : -EBADF;
}
