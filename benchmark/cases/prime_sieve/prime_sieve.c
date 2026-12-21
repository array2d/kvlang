#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static long prime_sieve(long limit, long *primes) {
    long count = 0;
    for (long n = 2; n <= limit; ++n) {
        bool is_prime = true;
        for (long d = 2; d < n; ++d)
            if (n % d == 0) {
                is_prime = false;
                break;
            }
        if (is_prime)
            primes[count++] = n;
    }
    return count;
}

int main(void) {
    long scale = atol(getenv("BENCH_SCALE"));
    long primes[scale];
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long count = prime_sieve(scale, primes);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ns = (t1.tv_sec - t0.tv_sec) * 1000000000L + (t1.tv_nsec - t0.tv_nsec);
    printf("primes up to %ld\n", scale);
    for (long index = 0; index < count; ++index)
        printf("  prime: %ld\n", primes[index]);
    printf("total primes up to %ld = %ld\n", scale, count);
    printf("__bench_ns: %ld\n", ns);
    return 0;
}
