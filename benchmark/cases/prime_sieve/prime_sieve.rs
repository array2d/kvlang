use std::time::Instant;

fn prime_sieve(limit: i64, primes: &mut [i64]) -> usize {
    let mut count = 0;
    let mut n = 2;
    while n <= limit {
        let mut is_prime = true;
        let mut d = 2;
        while d < n {
            if n % d == 0 {
                is_prime = false;
                break;
            }
            d += 1;
        }
        if is_prime {
            primes[count] = n;
            count += 1;
        }
        n += 1;
    }
    count
}

fn main() {
    let scale: i64 = std::env::var("BENCH_SCALE").unwrap().parse().unwrap();
    let mut primes = vec![0; scale as usize];
    let t0 = Instant::now();
    let count = prime_sieve(scale, &mut primes);
    let ns = t0.elapsed().as_nanos();
    println!("primes up to {}", scale);
    for prime in &primes[..count] {
        println!("  prime: {}", prime);
    }
    println!("total primes up to {} = {}", scale, count);
    println!("__bench_ns: {}", ns);
}
