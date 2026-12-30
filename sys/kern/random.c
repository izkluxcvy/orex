#include <stddef.h>
#include <stdint.h>

#include <crypto.h>
#include <errno.h>
#include <ktime.h>
#include <machdep.h>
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

// Entropy goes into a SHA-256 pool; output is ChaCha20 under a key the pool
// reseeds, the key replaced after each request (fast key erasure) so that
// output already given cannot be recovered. Seeded once 256 bits have been
// credited: RDSEED/RDRAND, virtio-rng, a root write of the saved seed, and
// interrupt timing a little at a time.

#define SEED_BITS    256
#define RESEED_BITS  128
#define RESEED_CALLS 1024 // a reseed at least this often, entropy or not

static struct spinlock lock; // for all below
static struct sha256 pool;
static int pool_bits; // credited since the last reseed, up to SEED_BITS
static uint8_t key[CHACHA20_KEY_SIZE];
static uint64_t nonce;
static unsigned call_count; // of random_fill, since the last reseed
static volatile bool is_seeded;
static struct waitq seed_waiters;

static void reseed_locked() {
    uint64_t cycles = machdep_read_cycles();
    struct sha256 hash = pool;
    sha256_add(&hash, key, sizeof key);
    sha256_add(&hash, &cycles, sizeof cycles);
    sha256_finish(&hash, key);
    sha256_add(&pool, key, sizeof key); // the pool moves on too
    pool_bits = 0;
    call_count = 0;
    nonce++;
}

static void wake_seed_waiters() {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    waitq_wakeup_all(&seed_waiters);
    poll_wakeup(); // /dev/random is readable now
    spin_unlock_irqrestore(&sched_lock, flags);
}

void random_add(const void *data, size_t size, int entropy_bits) {
    // Mix it into the pool, with the cycle count
    uint64_t cycles = machdep_read_cycles();
    uint64_t flags = spin_lock_irqsave(&lock);
    sha256_add(&pool, &cycles, sizeof cycles);
    sha256_add(&pool, data, size);
    int missing_bits = SEED_BITS - pool_bits;
    pool_bits += entropy_bits < missing_bits ? entropy_bits : missing_bits;

    // Seeded for the first time?
    bool is_first_seed = !is_seeded && pool_bits == SEED_BITS;
    if (is_first_seed) {
        reseed_locked();
        is_seeded = true;
    }
    spin_unlock_irqrestore(&lock, flags);

    // Tell it outside the lock
    if (is_first_seed) {
        printf("random: seeded, %lu ms after boot\n",
               time_get_mono() / 1000000);
        wake_seed_waiters();
    }
}

#define SAMPLE_COUNT 8
#define SAMPLES_BITS 2 // what so many samples are credited with, together

// Interrupt times, gathered on each CPU until there are enough to be worth the
// pool's lock.
struct time_samples {
    uint64_t values[SAMPLE_COUNT];
    unsigned added_count;
};

void random_add_interrupt(unsigned vector) {
    static struct time_samples samples_of_cpu[MAXCPU];

    struct time_samples *samples = &samples_of_cpu[curcpu()->id];
    samples->values[samples->added_count % SAMPLE_COUNT] ^=
        machdep_read_cycles() << 8 ^ vector;
    samples->added_count++;
    if (samples->added_count % SAMPLE_COUNT == 0) {
        random_add(samples->values, sizeof samples->values, SAMPLES_BITS);
    }
}

void random_init() {
    spin_lock_init(&lock, "random");
    waitq_init(&seed_waiters);
    sha256_start(&pool);

    // Make a first key for those who do not wait: not secret, but not the same
    // each boot
    uint64_t times[] = {machdep_read_cycles(), time_get_real()};
    random_add(times, sizeof times, 0);
    reseed_locked();

    // Take 512 bits from the CPU's own source
    int bits_per_word = 0;
    const char *source_name = machdep_find_random_source(&bits_per_word);
    uint64_t words[8] = {};
    int got_count = 0;
    for (int i = 0; i < 8; i++) {
        if (machdep_read_random(&words[i])) {
            got_count++;
        }
    }
    int entropy_bits = got_count * bits_per_word;
    random_add(words, sizeof words, entropy_bits);
    memset(words, 0, sizeof words);
    printf("random: %s, %d bits from it\n", source_name, entropy_bits);
}

bool random_is_seeded() { return is_seeded; }

void random_fill(void *out, size_t size) {
    uint8_t *dest = out;
    uint8_t block[CHACHA20_BLOCK_SIZE];
    uint64_t flags = spin_lock_irqsave(&lock);

    // Reseed now and then; not before the seed is whole, for that would use it
    // up in parts
    call_count++;
    if (is_seeded && (pool_bits >= RESEED_BITS || call_count >= RESEED_CALLS)) {
        reseed_locked();
    }

    // Output from blocks 1, 2, ...
    for (uint64_t counter = 1; size > 0; counter++) {
        chacha20_make_block(block, key, counter, nonce);
        size_t n = size < sizeof block ? size : sizeof block;
        memcpy(dest, block, n);
        dest += n;
        size -= n;
    }

    // Block 0 is the next key
    chacha20_make_block(block, key, 0, nonce);
    memcpy(key, block, sizeof key);
    spin_unlock_irqrestore(&lock, flags);
    memset(block, 0, sizeof block);
}

#define GRND_NONBLOCK 1
#define GRND_RANDOM   2

int random_wait_for_seed(bool nonblock) {
    if (is_seeded) {
        return 0;
    }
    if (nonblock) {
        return -EAGAIN;
    }
    int err = 0;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (!is_seeded && !err) {
        err = waitq_sleep_intr(&seed_waiters);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err;
}

long sys_getrandom(void *user_buf, size_t size, long flags) {
    // Check the flags
    if (flags & ~(GRND_NONBLOCK | GRND_RANDOM)) {
        return -EINVAL;
    }

    // Wait for the seed
    int err = random_wait_for_seed(flags & GRND_NONBLOCK);
    if (err) {
        return err;
    }

    // Copy out a chunk at a time, until a signal comes
    uint8_t chunk[256];
    size_t done = 0;
    while (done < size) {
        size_t chunk_size =
            size - done < sizeof chunk ? size - done : sizeof chunk;
        random_fill(chunk, chunk_size);
        if (copy_to_user((uint8_t *)user_buf + done, chunk, chunk_size) != 0) {
            err = -EFAULT;
            break;
        }
        done += chunk_size;
        if (signal_is_pending()) {
            break;
        }
    }
    memset(chunk, 0, sizeof chunk);
    return done ? (long)done : err;
}
