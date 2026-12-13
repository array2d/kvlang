#pragma once
#include <stdbool.h>
#include <stdint.h>


int kvlangDefRwir(void *kvspace, const char *opcode,
                  const char *const *rp, int32_t nr,
                  const char *const *wp, int32_t nw);

int kvlangRwirextHandoff(void *kvspace, const char *vtid, const char *pc);

char *kvlangRwirextNextPc(const char *pc);

char *kvlangRwirextParams(void *kvspace, const char *pc);

char *kvlangRwirextResolveRead(void *kvspace, const char *pc, int idx);

char *kvlangRwirextResolveReadPath(void *kvspace, const char *pc, int idx);

char *kvlangRwirextResolveWrite(void *kvspace, const char *pc, int idx);

bool kvlangLangtypeValid(const char *expr);
bool kvlangLangtypeMatch(const char *expr, const char *kind, int32_t ndim,
                           const int32_t *dims);
