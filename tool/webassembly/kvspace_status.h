#include <errno.h>
#undef ENOENT
#define ENOENT 2
#include <kvspace/kvspace.h>
#define ENODATA 61
