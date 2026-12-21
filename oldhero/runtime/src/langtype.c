#include "runtime_internal.h"


static bool kind_equal(const char *s, size_t len, const char *k) {
    size_t kl = strlen(k);
    return len == kl && memcmp(s, k, len) == 0;
}

static bool known_kind(const char *s, size_t len) {
    return kind_equal(s, len, KVSPACE_KIND_BOOL) ||
           kind_equal(s, len, KVSPACE_KIND_INT8) || kind_equal(s, len, KVSPACE_KIND_INT16) ||
           kind_equal(s, len, KVSPACE_KIND_INT32) || kind_equal(s, len, KVSPACE_KIND_INT64) ||
           kind_equal(s, len, KVSPACE_KIND_UINT8) || kind_equal(s, len, KVSPACE_KIND_UINT16) ||
           kind_equal(s, len, KVSPACE_KIND_UINT32) || kind_equal(s, len, KVSPACE_KIND_UINT64) ||
           kind_equal(s, len, KVSPACE_KIND_FLOAT32) || kind_equal(s, len, KVSPACE_KIND_FLOAT64) ||
           kind_equal(s, len, KVSPACE_KIND_FLOAT16) || kind_equal(s, len, KVSPACE_KIND_BFLOAT16) ||
           kind_equal(s, len, KVSPACE_KIND_FLOAT8_E4M3) || kind_equal(s, len, KVSPACE_KIND_FLOAT8_E5M2) ||
           kind_equal(s, len, KVSPACE_KIND_CHAR) || kind_equal(s, len, KVSPACE_KIND_CHAR_UTF8) ||
           kind_equal(s, len, KVSPACE_KIND_CHAR_ASCII) ||
           kind_equal(s, len, KVSPACE_KIND_MAP) ||
           kind_equal(s, len, KVSPACE_KIND_RWIR) || kind_equal(s, len, KVSPACE_KIND_RWFUNC) ||
           kind_equal(s, len, KVSPACE_KIND_SCOPE) || kind_equal(s, len, KVSPACE_KIND_DEF_STRUCT) ||
           kind_equal(s, len, KVSPACE_KIND_TIME) ||
           kind_equal(s, len, KVSPACE_KIND_DURATION);
}

static bool valid_structref(const char *s, size_t len) {
    if (len < 2 || s[0] != '/') return false;
    size_t seg = 0;
    for (size_t i = 1; i < len; i++) {
        if (s[i] == '/') {
            if (seg == 0) return false;
            seg = 0;
            continue;
        }
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_'))
            return false;
        seg++;
    }
    return seg > 0;
}

static bool valid_base(const char *s, size_t len) {
    if (len == 0) return false;
    return known_kind(s, len);
}

static bool elem_is_variable(const char *s, size_t len) {
    return len == 1 && (s[0] == '?' || s[0] == '*' || s[0] == '+');
}

static bool valid_elem(const char *s, size_t len) {
    if (len == 0) return false;
    if (len == 1 && (s[0] == '.' || s[0] == '?' || s[0] == '*' || s[0] == '+')) return true;
    for (size_t i = 0; i < len; i++)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

static bool valid_dims(const char *s, size_t len) {
    if (len == 0) return true;
    const char *p = s, *end = s + len;
    int nvar = 0;
    while (p < end) {
        const char *comma = memchr(p, ',', (size_t)(end - p));
        size_t seg = comma ? (size_t)(comma - p) : (size_t)(end - p);
        if (!valid_elem(p, seg)) return false;
        if (elem_is_variable(p, seg) && ++nvar > 1) return false;
        p += seg + (comma ? 1 : 0);
    }
    return true;
}

static bool valid_atom(const char *s, size_t len) {
    if (len == 0) return false;
    if (s[0] == '/') return valid_structref(s, len);
    const char *p = s;
    if (*p == '[') {
        const char *end = memchr(p, ']', len);
        if (!end) return false;
        if (!valid_dims(p + 1, (size_t)(end - p - 1))) return false;
        p = end + 1;
        if (p >= s + len) return false;
    }
    return valid_base(p, (size_t)(s + len - p));
}

bool kvlangLangtypeValid(const char *expr) {
    if (!expr) return false;
    if (!*expr) return true;
    const char *p = expr;
    const char *end = expr + strlen(expr);
    for (;;) {
        const char *pipe = memchr(p, '|', (size_t)(end - p));
        size_t len = pipe ? (size_t)(pipe - p) : (size_t)(end - p);
        if (!valid_atom(p, len)) return false;
        if (!pipe) break;
        p = pipe + 1;
        if (p >= end) return false;
    }
    return true;
}

static bool base_match(const char *s, size_t len, const char *kind) {
    return kind_equal(s, len, kind);
}

static bool fixed_elem_match(const char *s, size_t len, int32_t d) {
    if (len == 1 && s[0] == '.') return true;
    long v = 0;
    for (size_t j = 0; j < len; j++) v = v * 10 + (s[j] - '0');
    return v == d;
}

static bool match_shape(const char *s, size_t len, int32_t ndim, const int32_t *dims) {
    if (len == 0) return ndim == 1;
    const char *seg[64]; size_t seglen[64]; int m = 0;
    const char *p = s, *end = s + len;
    int vpos = -1;
    while (p < end && m < 64) {
        const char *comma = memchr(p, ',', (size_t)(end - p));
        size_t l = comma ? (size_t)(comma - p) : (size_t)(end - p);
        seg[m] = p; seglen[m] = l;
        if (elem_is_variable(p, l)) vpos = m;
        m++;
        p += l + (comma ? 1 : 0);
    }
    if (vpos < 0) {
        if (ndim != m) return false;
        for (int i = 0; i < m; i++)
            if (!fixed_elem_match(seg[i], seglen[i], dims[i])) return false;
        return true;
    }
    int f = m - 1;
    int rem = ndim - f;
    char q = seg[vpos][0];
    if (q == '?' && !(rem == 0 || rem == 1)) return false;
    if (q == '*' && rem < 0) return false;
    if (q == '+' && rem < 1) return false;
    for (int i = 0; i < vpos; i++)
        if (!fixed_elem_match(seg[i], seglen[i], dims[i])) return false;
    int suf = m - 1 - vpos;
    for (int k = 0; k < suf; k++)
        if (!fixed_elem_match(seg[vpos + 1 + k], seglen[vpos + 1 + k], dims[ndim - suf + k]))
            return false;
    return true;
}

static bool match_atom(const char *s, size_t len, const char *kind, int32_t ndim, const int32_t *dims) {
    if (s[0] == '[') {
        const char *end = memchr(s, ']', len);
        if (!end) return false;
        if (!match_shape(s + 1, (size_t)(end - s - 1), ndim, dims)) return false;
        return base_match(end + 1, (size_t)(s + len - end - 1), kind);
    }
    return base_match(s, len, kind) && ndim == 0;
}

bool kvlangLangtypeMatch(const char *expr, const char *kind, int32_t ndim, const int32_t *dims) {
    if (!expr || !kind) return false;
    if (!*expr) return true;
    const char *end = expr + strlen(expr);
    const char *p = expr;
    while (p < end) {
        const char *pipe = memchr(p, '|', (size_t)(end - p));
        size_t len = pipe ? (size_t)(pipe - p) : (size_t)(end - p);
        if (match_atom(p, len, kind, ndim, dims)) return true;
        if (!pipe) break;
        p = pipe + 1;
    }
    return false;
}
