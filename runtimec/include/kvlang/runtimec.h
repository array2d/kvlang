#ifndef KVLANG_RUNTIMEC_H
#define KVLANG_RUNTIMEC_H


#if defined(_WIN32)
#  if defined(KVLANG_RUNTIMEC_BUILDING_LIBRARY)
#    define KVLANG_RUNTIMEC_EXPORT __declspec(dllexport)
#  else
#    define KVLANG_RUNTIMEC_EXPORT __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define KVLANG_RUNTIMEC_EXPORT __attribute__((visibility("default")))
#else
#  define KVLANG_RUNTIMEC_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void *kvlang_runtime_kvspace_handler_t;

typedef struct kvlang_runtime kvlang_runtime_t;

KVLANG_RUNTIMEC_EXPORT kvlang_runtime_t *kvlang_runtime_create(
    kvlang_runtime_kvspace_handler_t kvspace_handler);

KVLANG_RUNTIMEC_EXPORT void kvlang_runtime_execute(
    kvlang_runtime_t *runtime, const char *vthread_identifier);

#ifdef __cplusplus
}
#endif

#endif
