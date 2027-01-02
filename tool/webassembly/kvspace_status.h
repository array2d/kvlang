#include <errno.h>
#pragma push_macro("ENOENT")
#undef ENOENT
#define ENOENT 2
#include <kvspace/kvspace.h>
#pragma pop_macro("ENOENT")
