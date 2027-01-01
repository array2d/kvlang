// def stdio/_readline() -> (W []char/utf32 #line, W bool #hasline)
#include "kvlang_runtime.h"

#include <readline/readline.h>
#include <readline/history.h>

static int rwkernel_stdio_readline(HostCall *call) {
    char *line = NULL;
    ssize_t length;
    if (isatty(STDIN_FILENO) && isatty(STDERR_FILENO)) {
        rl_outstream = stderr;
        line = readline("");
        length = line ? (ssize_t)strlen(line) : -1;
        if (length > 0) add_history(line);
    } else {
        size_t capacity = 0;
        length = getline(&line, &capacity, stdin);
        if (length > 0 && line[length - 1] == '\n') {
            --length;
            if (length && line[length - 1] == '\r') --length;
        }
    }
    uint8_t hasline = length >= 0;
    int status = ferror(stdin) ? -EIO : put_text(call, hasline ? line : "", hasline ? (size_t)length : 0);
    free(line);
    return status ? status : put_result(call, 1, "bool", &hasline, sizeof hasline);
}
