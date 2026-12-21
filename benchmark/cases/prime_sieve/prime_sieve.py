import os
import time


def prime_sieve(limit: int, primes: list) -> int:
    count = 0
    n = 2
    while n <= limit:
        is_prime = True
        d = 2
        while d < n:
            if n % d == 0:
                is_prime = False
                break
            d += 1
        if is_prime:
            primes[count] = n
            count += 1
        n += 1
    return count


scale = int(os.environ["BENCH_SCALE"])
primes = [0] * scale
t0 = time.perf_counter_ns()
count = prime_sieve(scale, primes)
t1 = time.perf_counter_ns()
print("primes up to", scale)
for index in range(count):
    print("  prime:", primes[index])
print("total primes up to", scale, "=", count)
print("__bench_ns:", t1 - t0)
