#include <stddef.h>
#include <stdint.h>

#include <crypto.h>
#include <errno.h>
#include <ktime.h>
#include <memcpy.h>
#include <memset.h>
#include <printf.h>
#include <random.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

#include <cpufunc.h>

#define SEED_BITS    256
#define RESEED_BITS  128
#define RESEED_CALLS 1024

static struct spinlock lock;
static struct sha256 pool;
static int pool_bits;
static uint8_t key[32];
static uint64_t nonce;
static unsigned calls;
static volatile bool seeded;
static struct waitq seeded_wq;

static bool rdseed_ok, rdrand_ok;

static bool hw64(uint64_t *v) {
    for (int i = 0; i < 10; i++) {
        unsigned char ok = 0;
        if (rdseed_ok) {
            __asm__ __volatile__("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        } else if (rdrand_ok) {
            __asm__ __volatile__("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        }
        if (ok) {
            return true;
        }
    }
    return false;
}

static void reseed_locked() {
    struct sha256 t = pool;
    uint64_t c = machdep_cycles();
    sha256_update(&t, key, sizeof(key));
    sha256_update(&t, &c, sizeof(c));
    sha256_final(&t, key);
    sha256_update(&pool, key, sizeof(key));
    pool_bits = 0;
    calls = 0;
    nonce++;
}

static void wake_seeded() {
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    waitq_wakeup_all(&seeded_wq);
    poll_wakeup();
    spin_unlock_irqrestore(&sched_lock, fl);
}

void random_add(const void *data, size_t n, int bits) {
    // Into the pool
    uint64_t c = machdep_cycles();
    uint64_t fl = spin_lock_irqsave(&lock);
    sha256_update(&pool, &c, sizeof(c));
    sha256_update(&pool, data, n);
    pool_bits += bits;

    // If seeded for the first time
    bool now = false;
    if (!seeded && pool_bits >= SEED_BITS) {
        reseed_locked();
        seeded = now = true;
    }
    spin_unlock_irqrestore(&lock, fl);

    // Tell
    if (now) {
        printf("random: seeded, %lu ms after boot\n",
               (unsigned long)(time_mono() / 1000000));
        wake_seeded();
    }
}

void random_irq(unsigned vector) {
    static struct {
        uint64_t t[8];
        unsigned n;
    } acc[64];
    unsigned cpu = curcpu()->id % 64;
    acc[cpu].t[acc[cpu].n++ & 7] ^= machdep_cycles() << 8 ^ vector;
    if ((acc[cpu].n & 7) == 0) {
        random_add(acc[cpu].t, sizeof(acc[cpu].t), 2);
    }
}

void random_init() {
    spin_lock_init(&lock, "random");
    waitq_init(&seeded_wq);
    sha256_init(&pool);

    // Check for hardware RNG support
    rdrand_ok = (cpuid(1).c >> 30) & 1;
    rdseed_ok = cpuid(0).a >= 7 && (cpuid(7).b >> 18) & 1;
    uint64_t v[8];
    int got = 0;

    // 512 bits from hardware RNG
    for (int i = 0; i < 8; i++) {
        got += hw64(&v[i]);
    }
    int bits = got * (rdseed_ok ? 64 : 32);

    // Add to pool
    uint64_t t[2] = {machdep_cycles(), (uint64_t)time_real()};
    random_add(t, sizeof(t), 0);
    random_add(v, sizeof(v), bits);
    memset(v, 0, sizeof(v));
    printf("random: %s, %d bits from it\n",
           rdseed_ok   ? "rdseed"
           : rdrand_ok ? "rdrand"
                       : "none",
           bits);
}

bool random_seeded() { return seeded; }

void random_fill(void *out, size_t n) {
    uint8_t *p = out;
    uint8_t blk[64];
    uint64_t fl = spin_lock_irqsave(&lock);

    // Reseed if needed
    if (pool_bits >= RESEED_BITS || ++calls >= RESEED_CALLS) {
        reseed_locked();
    }

    // Output
    uint64_t ctr = 1;
    while (n) {
        chacha20_block(key, ctr++, nonce, blk);
        size_t k = n < sizeof(blk) ? n : sizeof(blk);
        memcpy(p, blk, k);
        p += k;
        n -= k;
    }

    // Block 0 is the next key
    chacha20_block(key, 0, nonce, blk);
    memcpy(key, blk, sizeof(key));
    spin_unlock_irqrestore(&lock, fl);
    memset(blk, 0, sizeof(blk));
}

#define GRND_NONBLOCK 1
#define GRND_RANDOM   2

int random_wait(bool nonblock) {
    if (seeded) {
        return 0;
    }
    if (nonblock) {
        return -EAGAIN;
    }
    int err = 0;
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    while (!seeded & !err) {
        err = waitq_sleep_intr(&seeded_wq);
    }
    spin_unlock_irqrestore(&sched_lock, fl);
    return err;
}

long sys_getrandom(void *ubuf, size_t n, long flags) {
    // Check flags
    if (flags & ~(long)(GRND_NONBLOCK | GRND_RANDOM)) {
        return -EINVAL;
    }

    // Wait for the seed
    int err = random_wait(flags & GRND_NONBLOCK);
    if (err) {
        return err;
    }

    // 256 bytes at a time
    uint8_t buf[256];
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < sizeof(buf) ? n - done : sizeof(buf);
        random_fill(buf, k);
        if (copy_to_user((uint8_t *)ubuf + done, buf, k) != 0) {
            memset(buf, 0, sizeof(buf));
            return done ? (long)done : -EFAULT;
        }
        done += k;
        if (done < n && signal_pending()) {
            break;
        }
    }
    memset(buf, 0, sizeof(buf));
    return (long)done;
}
