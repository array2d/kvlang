// def _input([]char/utf32|[]char/utf8 #prompt) -> ([]char/utf32 #line) on cpu
#include "kvlang_runtime.h"

#include <readline/readline.h>
#include <readline/history.h>

static int rwkernel_input(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    char *line = NULL;
    size_t size = 0;
    if (isatty(STDIN_FILENO)) {
        line = readline(call->inputs[0].text);
        if (line && *line)
            add_history(line);
    } else {
        fputs(call->inputs[0].text, stdout);
        fflush(stdout);
        if (getline(&line, &size, stdin) < 0) {
            free(line);
            line = NULL;
        }
    }
    int status = put_text(call, line ? line : "", line ? strcspn(line, "\r\n") : 0);
    free(line);
    return status;
}
