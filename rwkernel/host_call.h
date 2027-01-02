#pragma once

#include "rwkernel_slot.h"
#include <kvlang/layout.h>
#include <kvlangxvalue/char_codec.h>
#include <kvlangxvalue/key.h>

typedef struct {
    KVLangSlot value;
    KVLangBinding binding;
    char *text;
    size_t length;
} HostOperand;

typedef struct {
    void *space;
    LayoutLibrary *library;
    const char *connection;
    unsigned reads, writes;
    HostOperand *inputs, *outputs;
    struct HostNetwork *network;
    struct HostWindow *window;
    struct HostMusic *music;
    uint64_t identifier;
    KVLangSlice name;
} HostCall;

typedef struct {
    const char *name;
    int reads, writes;
    const char **signature;
    int (*execute)(HostCall *);
    const char *digest;
} HostKernel;

static bool vector_of(KVLangSlice type, const char *element) {
    const uint8_t *end = memchr(type.data, ']', type.length);
    return end && type.data[0] == '[' && !memchr(type.data, ',', end - type.data) &&
           slot_is((KVLangSlice){end + 1, type.length - (end + 1 - type.data)}, element);
}

static int decode_array(HostOperand *operand) {
    NdarrayShape shape;
    int status = ndarray_inspect(operand->value, NULL, &shape);
    if (status) return status;
    FILE *stream = open_memstream(&operand->text, &operand->length);
    if (!stream) return -errno;
    fputc('[', stream);
    for (size_t index = 0; index < shape.elements; ++index) {
        char text[64];
        size_t length;
        const uint8_t *body = operand->value.body.data + index * shape.width;
        if (!kvlangXvalueTextFromBytes(shape.element, strlen(shape.element), body, shape.width,
                                       text, sizeof text, &length, NULL)) {
            status = -EINVAL;
            break;
        }
        if (index) fputc(',', stream);
        fwrite(text, 1, length, stream);
    }
    fputc(']', stream);
    if (ferror(stream)) status = -EIO;
    return fclose(stream) ? -EIO : status;
}

static int decode_text(HostOperand *operand) {
    KVLangSlot value = operand->value;
    bool bytes = vector_of(value.type, "uint8") || vector_of(value.type, "char/utf8") || vector_of(value.type, "char/ascii");
    if (*value.type.data == '[' && !bytes && !slot_string(value))
        return decode_array(operand);
    size_t capacity = value.body.length + 64;
    operand->text = malloc(capacity);
    if (!operand->text)
        return -ENOMEM;
    if (bytes) {
        memcpy(operand->text, value.body.data, value.body.length);
        operand->length = value.body.length;
    } else {
        const char *type = (const char *)value.type.data;
        size_t length = value.type.length;
        if (slot_string(value)) {
            type = "[]char/utf32";
            length = strlen(type);
        }
        if (!kvlangXvalueTextFromBytes(type, length, value.body.data, value.body.length,
                                       operand->text, capacity, &operand->length, NULL))
            return -EINVAL;
    }
    operand->text[operand->length] = 0;
    return 0;
}

static int put_result(HostCall *call, unsigned index, const char *type, const void *data, size_t length) {
    if (index >= call->writes || !call->outputs[index].binding.path.length)
        return 0;
    HostOperand *output = &call->outputs[index];
    if (output->value.type.length && !slot_is(output->value.type, type))
        return -EINVAL;
    if (length > UINT32_MAX)
        return -EOVERFLOW;
    KVLangSlice path = output->binding.path;
    return slot_write(call->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, data, length, type);
}

static int host_vector_destination(HostCall *call, unsigned index, const char *element, uint64_t count,
                                   unsigned width, uint8_t **body) {
    if (count > UINT32_MAX / width) return -EOVERFLOW;
    char type[sizeof "[4294967295]char/utf32"];
    int length = snprintf(type, sizeof type, "[%u]%s", (unsigned)count, element);
    HostOperand *output = &call->outputs[index];
    if (output->value.type.length && !slot_type_matches(output->value.type, (KVLangSlice){(uint8_t *)type, length}))
        return -EINVAL;
    KVLangSlice path = output->binding.path;
    return slot_destination(call->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY,
                            type, count * width, body);
}

static int put_bytes(HostCall *call, unsigned index, const void *data, size_t length) {
    if (!call->outputs[index].binding.path.length) return 0;
    uint8_t *body;
    int status = host_vector_destination(call, index, "uint8", length, 1, &body);
    if (!status && length) memmove(body, data, length);
    return status;
}

static int put_integer(HostCall *call, int64_t value) {
    return put_result(call, 0, "int64", &value, sizeof value);
}

static KVLangSlice host_payload(const HostOperand *operand) {
    return operand->text ? (KVLangSlice){(const uint8_t *)operand->text, operand->length} : operand->value.body;
}

static int print_values(FILE *stream, const HostCall *call) {
    const HostOperand *separator = call->inputs, *ending = separator + 1;
#ifndef __wasi__
    flockfile(stream);
#endif
    for (unsigned index = 2; index < call->reads; ++index) {
        if (index > 2) fwrite(separator->text, 1, separator->length, stream);
        KVLangSlice payload = host_payload(&call->inputs[index]);
        fwrite(payload.data, 1, payload.length, stream);
    }
    fwrite(ending->text, 1, ending->length, stream);
    int status = fflush(stream) || ferror(stream) ? -EIO : 0;
#ifndef __wasi__
    funlockfile(stream);
#endif
    return status;
}

static bool valid_c_strings(const HostCall *call, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        HostOperand *input = &call->inputs[i];
        if (!input->text && input->value.type.length && vector_of(input->value.type, "uint8") && decode_text(input)) return false;
        if (!input->text || memchr(input->text, 0, input->length)) return false;
    }
    return true;
}
