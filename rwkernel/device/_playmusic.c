// def device/_playmusic(R []uint8 #wave) -> (W /device/)
#include "kvlang_runtime.h"
#include "music.h"

static void SDLCALL music_callback(void *context, uint8_t *output, int length) {
    HostMusic *music = context;
    uint32_t remaining = music->length - music->position;
    uint32_t copied = SDL_min(remaining, (uint32_t)length);
    memcpy(output, music->samples + music->position, copied);
    memset(output + copied, music->silence, length - copied);
    music->position += copied;
    if (!remaining) SDL_AtomicSet(&music->finished, 1);
}

static int rwkernel_device_playmusic(HostCall *call) {
    KVLangSlice wave = call->inputs[0].value.body;
    if (wave.length > INT_MAX) return -EOVERFLOW;
    SDL_SetHint(SDL_HINT_WAVE_TRUNCATION, "verystrict");
    HostMusic track = {0};
    SDL_AudioSpec format, obtained;
    SDL_RWops *source = SDL_RWFromConstMem(wave.data, (int)wave.length);
    if (!source || !SDL_LoadWAV_RW(source, 1, &format, &track.samples, &track.length)) {
        fprintf(stderr, "device/_playmusic: %s\n", SDL_GetError());
        return -EBADMSG;
    }
    int status = track.length ? music_finish(call->music, call->space) : -EBADMSG;
    if (status) goto release;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) goto unavailable;
    format.callback = music_callback;
    format.userdata = call->music;
    format.samples = 512;
    track.device = SDL_OpenAudioDevice(NULL, 0, &format, &obtained, 0);
    if (!track.device) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        goto unavailable;
    }
    KVLangSlice path = call->outputs[0].binding.path;
    kvspace_anchor_t root;
    status = kvspaceAnchorOf(call->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, &root);
    if (!status) status = device_directory(call, &root, "music", &track.directory);
    if (status) {
        music_release(&track);
        return status;
    }
    track.silence = obtained.silence;
    *call->music = track;
    SDL_PauseAudioDevice(track.device, 0);
    return music_publish(call->music, call->space, SDL_AUDIO_PLAYING);
unavailable:
    fprintf(stderr, "device/_playmusic: %s\n", SDL_GetError());
    status = -ENODEV;
release:
    SDL_FreeWAV(track.samples);
    return status;
}
