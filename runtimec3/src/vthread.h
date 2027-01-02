#pragma once

#include "kvlang_runtime.h"

int reservevthread(void *space, uint64_t *counter, uint64_t *identifier);
int setvthreadstatus(void *space, uint64_t identifier, const char *value);
