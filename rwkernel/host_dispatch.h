#pragma once

#define KVLANG_HOST_KERNELS
#include "rwkernel_entries.h"

static bool accepts_type(const char *choices, KVLangSlice actual) {
    while (*choices) {
        size_t length = strcspn(choices, "|");
        if (slot_type_matches((KVLangSlice){(const uint8_t *)choices, length}, actual))
            return true;
        choices += length;
        if (*choices)
            ++choices;
    }
    return false;
}

static int dispatch(HostCall *call, KVLangSlice name) {
    for (size_t i = 0; i < sizeof host_kernels / sizeof *host_kernels; ++i) {
        const HostKernel *kernel = &host_kernels[i];
        if (!slot_is(name, kernel->name))
            continue;
        int status = check_implementation(call->space, kernel->name, kernel->digest, false);
        if (status) return status;
        int reads = call->reads;
        if (kernel->reads < 0 ? reads < -kernel->reads - 1 : reads != kernel->reads)
            return -EINVAL;
        if (call->writes != (unsigned)kernel->writes)
            return -EINVAL;
        unsigned count = abs(kernel->reads);
        for (unsigned index = 0; index < call->reads; ++index) {
            const char *type = kernel->signature[index < count ? index : count - 1];
            HostOperand *input = &call->inputs[index];
            if (!input->binding.path.length)
                continue;
            if (strcmp(type, "[]bit") && !accepts_type(type, input->value.type))
                return -EINVAL;
            if (*input->value.type.data == '[' && !slot_string_encoding(input->value) &&
                (strcmp(type, "[]bit") || vector_of(input->value.type, "uint8"))) continue;
            if (*input->value.type.data != '\'' && !slot_is(input->value.type, "map") && !slot_is(input->value.type, "index")) {
                int status = decode_text(input);
                if (status)
                    return status;
            }
        }
        for (unsigned index = 0; index < call->writes; ++index) {
            KVLangSlice type = call->outputs[index].value.type;
            if (type.length && !accepts_type(kernel->signature[count + index], type))
                return -EINVAL;
        }
        return kernel->execute(call);
    }
    return -ENOSYS;
}

static int bind_operands(void *context, KVLangHostRequest *request, KVLangSlice name, uint16_t reads, uint16_t writes) {
    HostCall *call = context;
    call->name = name;
    call->inputs = calloc(reads + writes + 1, sizeof(HostOperand));
    if (!call->inputs) return -ENOMEM;
    call->outputs = call->inputs + reads;
    call->reads = reads;
    call->writes = writes;
    for (unsigned index = 0; index < call->reads + call->writes; ++index) {
        int column = index < reads ? -(int)index - 1 : (int)(index - reads + 1);
        HostOperand *slot = &call->inputs[index];
        int status = bindhostoperand(request, column, &slot->value, &slot->binding);
        if (status) return status;
    }
    return 0;
}

static int service(KVLangRuntime *runtime, HostCall call) {
    int status = bindhostcall(runtime, call.identifier, bind_operands, &call);
    if (!status) status = dispatch(&call, call.name);
    for (unsigned index = 0; index < call.reads; ++index) free(call.inputs[index].text);
    free(call.inputs);
    return completehostcall(runtime, call.identifier, status);
}
