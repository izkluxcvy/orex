#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <threads.h>
#include <time.h>

static sem_t ticked;
static int ticks;

static void on_tick(union sigval v) {
    printf("tick %d from %s\n", ++ticks, (char *)v.sival_ptr);
    sem_post(&ticked);
}

static mtx_t lock;
static long total;
static once_flag once = ONCE_FLAG_INIT;

static void setup() { printf("set up once\n"); }

static int add(void *arg) {
    call_once(&once, setup);
    for (int i = 0; i < 1000; i++) {
        mtx_lock(&lock);
        total += (long)arg;
        mtx_unlock(&lock);
    }
    return (int)(long)arg;
}

int main() {
    sem_init(&ticked, 0, 0);
    struct sigevent sev = {.sigev_notify = SIGEV_THREAD,
                           .sigev_value.sival_ptr = "timer"};
    sev.sigev_notify_function = on_tick;
    timer_t t;
    timer_create(CLOCK_MONOTONIC, &sev, &t);
    struct itimerspec every = {.it_value = {0, 100000000},
                               .it_interval = {0, 100000000}};
    timer_settime(t, 0, &every, nullptr);
    for (int i = 0; i < 3; i++) {
        sem_wait(&ticked);
    }
    timer_delete(t);

    mtx_init(&lock, mtx_plain);
    thrd_t th[3];
    for (long i = 0; i < 3; i++) {
        thrd_create(&th[i], add, (void *)(i + 1));
    }
    int sum = 0;
    for (int i = 0; i < 3; i++) {
        int r;
        thrd_join(th[i], &r);
        sum += r;
    }
    printf("threads returned %d, total=%ld\n", sum, total);
    return 0;
}
