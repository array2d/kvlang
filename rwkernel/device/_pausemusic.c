// def device/_pausemusic(R bool #paused) -> (RW /device/)
#include "kvlang_runtime.h"
#include "music.h"

static int rwkernel_device_pausemusic(HostCall *call) {
    HostMusic *music = call->music;
    if (music_state(music) == SDL_AUDIO_STOPPED) return -ENODEV;
    bool paused = call->inputs[0].value.body.data[0];
    SDL_PauseAudioDevice(music->device, paused);
    return music_publish(music, call->space, paused ? SDL_AUDIO_PAUSED : SDL_AUDIO_PLAYING);
}
