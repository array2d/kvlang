// def audio/_encodewave(R []float64 #samples, R int64 #rate, R int64 #channels) -> (W []uint8 #wave)
#include "kvlang_runtime.h"
#include <math.h>

static void wave_write16(uint8_t *bytes, uint16_t value) {
    bytes[0] = value;
    bytes[1] = value >> 8;
}

static void wave_write32(uint8_t *bytes, uint32_t value) {
    wave_write16(bytes, value);
    wave_write16(bytes + 2, value >> 16);
}

static int rwkernel_audio_encodewave(HostCall *call) {
    KVLangSlot samples = call->inputs[0].value;
    NdarrayShape shape;
    int status = ndarray_inspect(samples, NULL, &shape);
    if (status) return status;
    int64_t rate, channels;
    if (!slot_integer(call->inputs[1].value, &rate) || !slot_integer(call->inputs[2].value, &channels) ||
        channels <= 0 || channels > UINT16_MAX / 2 || rate <= 0 || rate > UINT32_MAX / (channels * 2) ||
        shape.elements % channels) return -EINVAL;
    uint32_t length = shape.elements * 2;
    uint8_t *wave;
    status = host_vector_destination(call, 0, "uint8", length + 44, 1, &wave);
    if (status) return status;
    memcpy(wave, "RIFF", 4);
    wave_write32(wave + 4, length + 36);
    memcpy(wave + 8, "WAVEfmt ", 8);
    wave_write32(wave + 16, 16);
    wave_write16(wave + 20, 1);
    wave_write16(wave + 22, channels);
    wave_write32(wave + 24, rate);
    wave_write32(wave + 28, rate * channels * 2);
    wave_write16(wave + 32, channels * 2);
    wave_write16(wave + 34, 16);
    memcpy(wave + 36, "data", 4);
    wave_write32(wave + 40, length);
    for (size_t index = 0; index < shape.elements; ++index) {
        double value;
        memcpy(&value, samples.body.data + index * sizeof value, sizeof value);
        if (!isfinite(value)) return -EDOM;
        double scaled = fmax(-32768.0, fmin(32767.0, value * 32768.0));
        wave_write16(wave + 44 + 2 * index, (int16_t)round(scaled));
    }
    return 0;
}
