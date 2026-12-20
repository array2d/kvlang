#include "runtime_internal.h"
#include <stdio.h>
static int failures;
static void check(const char *prefix, const char *key, bool want) {
    size_t n = kvlangSubtreeBaseLen(prefix);
    bool got = kvlangKeyInSubtree(key, prefix, n);
    if (got != want) {
        failures++;
        fprintf(stderr, "FAIL: prefix=%s key=%s got %d want %d\n", prefix,
                key, got, want);
    }
}
int main(void) {
    check("/m", "/m", true);
    check("/m", "/m/x", true);
    check("/m", "/m\xC2\xB7k", true);
    check("/m", "/m\xC2\xB7k\xC2\xB7j", true);
    check("/m", "/m\xE2\x80\xA5lib", true);
    check("/m", "/mm", false);
    check("/m", "/m.k", false);
    check("/m", "/m\xC2\xB8", false);
    check("/m", "/m\xE2\x80\xA6", false);
    check("/m", "/n\xC2\xB7k", false);
    check("/m", "/", false);
    check("/m/", "/m", true);
    check("/m/", "/m\xC2\xB7k", true);
    check("/m/", "/m/x", true);
    check("/m/", "/mm", false);
    check("/m\xC2\xB7", "/m", true);
    check("/m\xC2\xB7", "/m\xC2\xB7k", true);
    check("/m\xC2\xB7", "/m/x", true);
    check("/m\xC2\xB7", "/mx", false);
    check("/m//", "/m/", true);
    check("/m//", "/m", false);
    check("/m\xC2\xB7k", "/m\xC2\xB7k/0", true);
    check("/m\xC2\xB7k", "/m\xC2\xB7kk", false);
    check("/", "/a", true);
    check("/", "/a\xC2\xB7k", true);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("subtree_boundary: ok\n");
    return 0;
}
