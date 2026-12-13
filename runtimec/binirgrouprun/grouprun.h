#ifndef BINIRGROUPRUN_GROUPRUN_H
#define BINIRGROUPRUN_GROUPRUN_H


#include <stdint.h>

#include <kvlang/binir.h>

#ifdef __cplusplus
extern "C" {
#endif

struct runtimec_runtime;

void binirgrouprun(struct runtimec_runtime *runtime,
                     const binir_group_t *group);

#ifdef __cplusplus
}
#endif

#endif
