// def stdio/_printf(R []char/utf32|[]char/utf8 #format, R []char/utf32|[]char/utf8|char/utf32|char/utf8|char/ascii|[]uint8|uint8|int64|bool|float64... #values) -> ()
#include "kvlang_runtime.h"

static int rwkernel_stdio_printf(HostCall *call) {
    if (!valid_c_strings(call, call->reads)) return -EINVAL;
    unsigned index = 1;
    for (const char *cursor = call->inputs[0].text; *cursor; ++cursor) {
        if (*cursor != '%') {
            if (putchar(*cursor) == EOF)
                return -EIO;
            continue;
        }
        const char *start = cursor++;
        if (*cursor == '%') {
            if (putchar('%') == EOF)
                return -EIO;
            continue;
        }
        cursor += strspn(cursor, "-+ #0");
        cursor += strspn(cursor, "0123456789");
        if (*cursor == '.')
            cursor += 1 + strspn(cursor + 1, "0123456789");
        char format[64];
        size_t length = cursor - start;
        if (!*cursor || length + 4 > sizeof format || index >= call->reads)
            return -EINVAL;
        memcpy(format, start, length);
        HostOperand *input = &call->inputs[index++];
        int written;
        int64_t integer;
        if (strchr("diouxX", *cursor)) {
            if (!slot_integer(input->value, &integer))
                return -EINVAL;
            snprintf(format + length, 4, "ll%c", *cursor);
            written = strchr("di", *cursor) ? printf(format, (long long)integer)
                                             : printf(format, (unsigned long long)integer);
        } else {
            format[length] = *cursor;
            format[length + 1] = 0;
            if (*cursor == 's')
                written = printf(format, input->text);
            else if (*cursor == 'c' && slot_integer(input->value, &integer))
                written = printf(format, (int)integer);
            else if (strchr("fFeEgG", *cursor) && slot_is(input->value.type, "float64") &&
                     input->value.body.length == sizeof(double)) {
                double number;
                memcpy(&number, input->value.body.data, sizeof number);
                written = printf(format, number);
            } else
                return -EINVAL;
        }
        if (written < 0)
            return -EIO;
    }
    return index == call->reads && !fflush(stdout) ? 0 : -EINVAL;
}
