#pragma once
#include "runtime_internal.h"


char *load_def_reads(kvspace_t *kv, const char *key, int *out_nr, int *out_dyn);
char *load_def_writes(kvspace_t *kv, const char *key, int *out_nw);

int check_read_types(kvspace_t *kv, const char *vtid, const char *pc,
                     const char *opcode, const char *def_sig, int def_nr,
                     int dynamic, kvlangParam_t *args, int nargs);
int check_write_types(kvspace_t *kv, const char *vtid, const char *pc,
                      const char *opcode, const char *def_sig, int def_nw);

int kvlangKvcpuCallOpcode(kvspace_t *kv, const char *vtid, const char *pc,
                          const char *status_known, const char *opcode,
                          kvlangParam_t *reads, int nr,
                          kvlangParam_t *writes, int nw, char *pc_out,
                          size_t pc_out_cap, bool *pc_feedback,
                          struct kvspaceKeyOff *pc_off,
                          struct kvspaceKeyOff *status_off,
                          void *pc_view_state,
                          kvlangExecCursor *cursor);

struct kvlangParkedFrame;
struct kvlangParkedFrame *kvlangParkedFrameGet(kvspace_t *kv, const char *vtid,
                                               int depth);
void kvlangParkedFramesCleanupAbove(kvspace_t *kv, const char *vtid,
                                    int min_depth);
void kvlangParkedFramesInvalidateAll(void *handle);
