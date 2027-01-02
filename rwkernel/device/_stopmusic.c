// def device/_stopmusic() -> (rw /device/)
#include "kvlang_runtime.h"
#include "music.h"

static int rwkernel_device_stopmusic(HostCall *call) {
    return music_finish(call->music, call->space);
}
