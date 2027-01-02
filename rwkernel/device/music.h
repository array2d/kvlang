#pragma once

#include "device.h"

enum { ACTIVE_MUSIC = -4102 };

typedef struct HostMusic {
    kvspace_anchor_t directory;
    SDL_AudioDeviceID device;
    uint8_t *samples, silence;
    uint32_t length, position;
    SDL_atomic_t finished;
} HostMusic;

static SDL_AudioStatus music_state(HostMusic *music) {
    if (!music->device || SDL_AtomicGet(&music->finished)) return SDL_AUDIO_STOPPED;
    return SDL_GetAudioDeviceStatus(music->device);
}

static int music_publish(HostMusic *music, void *space, SDL_AudioStatus state) {
    uint8_t playing = state == SDL_AUDIO_PLAYING, paused = state == SDL_AUDIO_PAUSED;
    int status = device_store(space, &music->directory, "playing", &playing, 1, "bool");
    return status ? status : device_store(space, &music->directory, "paused", &paused, 1, "bool");
}

static void music_release(HostMusic *music) {
    SDL_CloseAudioDevice(music->device);
    SDL_FreeWAV(music->samples);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

static int music_finish(HostMusic *music, void *space) {
    if (!music->device) return 0;
    music_release(music);
    int status = music_publish(music, space, SDL_AUDIO_STOPPED);
    *music = (HostMusic){0};
    return status;
}
