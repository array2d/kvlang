// def device/_musicplaying() -> (rw /device/, W bool #playing)
#include "kvlang_runtime.h"
#include "music.h"

static int rwkernel_device_musicplaying(HostCall *call) {
    SDL_AudioStatus state = music_state(call->music);
    int status = state == SDL_AUDIO_STOPPED ? music_finish(call->music, call->space) : 0;
    uint8_t playing = state == SDL_AUDIO_PLAYING;
    return status ? status : put_result(call, 1, "bool", &playing, 1);
}
