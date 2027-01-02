// def audio/_decodewave(R []uint8 #wave) -> (W []float64 #samples, W int64 #rate, W int64 #channels)
#include "kvlang_runtime.h"

static uint16_t wave_read16(const uint8_t *bytes) {
    return bytes[0] | bytes[1] << 8;
}

static uint32_t wave_read32(const uint8_t *bytes) {
    return wave_read16(bytes) | (uint32_t)wave_read16(bytes + 2) << 16;
}

static int rwkernel_audio_decodewave(HostCall *call) {
    KVLangSlice wave = call->inputs[0].value.body;
    const uint8_t *bytes = wave.data;
    if (wave.length < 12 || memcmp(bytes, "RIFF", 4) || memcmp(bytes + 8, "WAVE", 4) ||
        wave_read32(bytes + 4) != wave.length - 8) return -EBADMSG;
    const uint8_t *samples = NULL;
    int64_t rate = 0, channels = 0;
    uint32_t count = 0;
    for (size_t offset = 12; offset < wave.length;) {
        if (wave.length - offset < 8) return -EBADMSG;
        const uint8_t *chunk = bytes + offset;
        size_t length = wave_read32(chunk + 4);
        offset += 8 + length + (length & 1);
        if (offset > wave.length) return -EBADMSG;
        if (!memcmp(chunk, "fmt ", 4)) {
            if (rate || length < 16) return -EBADMSG;
            if (wave_read16(chunk + 8) != 1 || wave_read16(chunk + 22) != 16) return -ENOTSUP;
            channels = wave_read16(chunk + 10);
            rate = wave_read32(chunk + 12);
            if (!rate || !channels || wave_read16(chunk + 20) != channels * 2 ||
                wave_read32(chunk + 16) != rate * channels * 2) return -EBADMSG;
        } else if (!memcmp(chunk, "data", 4)) {
            if (!rate || samples || length % (channels * 2)) return -EBADMSG;
            samples = chunk + 8;
            count = length / 2;
        }
    }
    if (!samples) return -EBADMSG;
    uint8_t *body;
    int status = host_vector_destination(call, 0, "float64", count, sizeof(double), &body);
    if (status) return status;
    for (uint32_t index = 0; index < count; ++index) {
        double value = (int16_t)wave_read16(samples + 2 * index) / 32768.0;
        memcpy(body + index * sizeof value, &value, sizeof value);
    }
    status = put_result(call, 1, "int64", &rate, sizeof rate);
    return status ? status : put_result(call, 2, "int64", &channels, sizeof channels);
}
