#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <kmalloc.h>
#include <ktime.h>
#include <printf.h>
#include <proc.h>
#include <resource.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <waitq.h>

// --- clocks ------------------------------------------------------------------

static uint64_t boot_cycles, cycles_hz;
static int64_t real_offset; // realtime minus monotonic, in ns

uint64_t time_get_mono() {
    if (!cycles_hz) {
        return 0;
    }
    uint64_t elapsed = machdep_read_cycles() - boot_cycles;
    return elapsed / cycles_hz * NSEC + elapsed % cycles_hz * NSEC / cycles_hz;
}

int64_t time_get_real() { return (int64_t)time_get_mono() + real_offset; }

void time_init() {
    cycles_hz = machdep_get_cycles_hz();
    boot_cycles = machdep_read_cycles();
    real_offset = (int64_t)rtc_read() * NSEC - (int64_t)time_get_mono();
    printf("time: %ld seconds since the epoch\n",
           (long)(time_get_real() / NSEC));
}

static uint64_t get_thread_cpu(struct thread *thread) {
    return thread->cpu_ns + (thread->state == THREAD_RUNNING
                                 ? time_get_mono() - thread->run_start
                                 : 0);
}

void time_count_switch(struct thread *prev, struct thread *next) {
    uint64_t now = time_get_mono();
    prev->cpu_ns += now - prev->run_start;
    next->run_start = now;
}

// Its threads' time, those gone included.
static uint64_t get_proc_cpu(const struct proc *proc) {
    uint64_t ns = proc->cpu_ns;
    for (struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        ns += get_thread_cpu(thread);
    }
    return ns;
}

uint64_t time_get_thread_cpu(struct thread *thread) {
    return get_thread_cpu(thread);
}
uint64_t time_get_proc_cpu(const struct proc *proc) {
    return get_proc_cpu(proc);
}

// Linux's encoding of clock_getcpuclockid: ~pid << 3, 2 for CPU time.
#define CPUCLOCK_PID(c)    (~(c) >> 3)
#define CPUCLOCK_SCHED     2
#define CPUCLOCK_PERTHREAD 4

static int clock_read(long clock, int64_t *ns) {
    // The system's clocks
    switch (clock) {
    case CLOCK_REALTIME:
    case CLOCK_REALTIME_COARSE:
        *ns = time_get_real();
        return 0;
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_MONOTONIC_COARSE:
    case CLOCK_BOOTTIME:
        *ns = time_get_mono();
        return 0;
    case CLOCK_THREAD_CPUTIME_ID:
        *ns = get_thread_cpu(curthread);
        return 0;
    }

    // A process's or a thread's CPU time
    if (clock != CLOCK_PROCESS_CPUTIME_ID &&
        (clock >= 0 || (clock & 3) != CPUCLOCK_SCHED)) {
        return -EINVAL;
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int err = 0;
    if (clock == CLOCK_PROCESS_CPUTIME_ID) {
        *ns = get_proc_cpu(curproc());
    } else if (clock & CPUCLOCK_PERTHREAD) {
        struct thread *thread = proc_find_thread_locked(CPUCLOCK_PID(clock));
        err = thread ? 0 : -EINVAL;
        if (thread) {
            *ns = get_thread_cpu(thread);
        }
    } else {
        struct proc *proc = proc_find_locked(CPUCLOCK_PID(clock));
        err = proc ? 0 : -EINVAL;
        if (proc) {
            *ns = get_proc_cpu(proc);
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err;
}

static bool is_cpu_clock(long clock) {
    return clock == CLOCK_PROCESS_CPUTIME_ID ||
           clock == CLOCK_THREAD_CPUTIME_ID || clock < 0;
}

// In ns, as far as an int64_t goes: past some 292 years, that far and no
// further.
int64_t timespec_to_ns(struct k_timespec ts) {
    return ts.sec > INT64_MAX / NSEC - 1 ? INT64_MAX : ts.sec * NSEC + ts.nsec;
}

static bool is_valid_timespec(struct k_timespec ts) {
    return ts.sec >= 0 && ts.nsec >= 0 && ts.nsec < NSEC;
}

int copy_timespec_in(const struct k_timespec *user_ts, int64_t *ns) {
    struct k_timespec ts;
    if (copy_from_user(&ts, user_ts, sizeof(ts)) != 0) {
        return -EFAULT;
    }
    if (!is_valid_timespec(ts)) {
        return -EINVAL;
    }
    *ns = timespec_to_ns(ts);
    return 0;
}

static int copy_timespec_out(struct k_timespec *user_ts, int64_t ns) {
    struct k_timespec ts = {ns / NSEC, ns % NSEC};
    return copy_to_user(user_ts, &ts, sizeof(ts));
}

long sys_clock_gettime(long clock, struct k_timespec *user_ts) {
    int64_t ns;
    int err = clock_read(clock, &ns);
    return err ? err : copy_timespec_out(user_ts, ns);
}

long sys_clock_getres(long clock, struct k_timespec *user_ts) {
    int64_t ns;
    int err = clock_read(clock, &ns);
    if (err || !user_ts) {
        return err;
    }
    bool coarse =
        clock == CLOCK_REALTIME_COARSE || clock == CLOCK_MONOTONIC_COARSE;
    return copy_timespec_out(user_ts, coarse ? TICK_NS : 1);
}

// --- timers ------------------------------------------------------------------

#define ITIMER_REAL    0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF    2

enum { KTIMER_WAKE, KTIMER_SIGNAL };

struct ktimer {
    uint64_t expires_at; // monotonic ns
    uint64_t interval;
    bool armed;
    int kind;
    // an absolute CLOCK_REALTIME time, kept in real_expires_at
    bool follows_real;
    int64_t real_expires_at;
    struct thread *thread; // KTIMER_WAKE
    struct proc *proc;     // KTIMER_SIGNAL
    int clock, signo, code, id;
    bool notify; // a signal is wanted at all
    int tid;     // SIGEV_THREAD_ID: that thread, not the process
    uint64_t value;
    bool pending; // its signal is out and not yet taken
    int overrun, last_overrun;
    struct ktimer *next;
};

static struct ktimer *armed_timers; // soonest first, under sched_lock

static void disarm(struct ktimer *timer) {
    if (!timer->armed) {
        return;
    }
    for (struct ktimer **link = &armed_timers; *link; link = &(*link)->next) {
        if (*link == timer) {
            *link = timer->next;
            break;
        }
    }
    timer->armed = false;
}

static void arm(struct ktimer *timer, uint64_t expires_at) {
    disarm(timer);
    timer->expires_at = expires_at;
    struct ktimer **link = &armed_timers;
    while (*link && (*link)->expires_at <= expires_at) {
        link = &(*link)->next;
    }
    timer->next = *link;
    *link = timer;
    timer->armed = true;
}

static void wake_sleeper(struct thread *thread) {
    thread->timed_out = true;
    if (thread->state == THREAD_BLOCKED && thread->sleep_queue) {
        waitq_remove(thread->sleep_queue, thread);
        thread->sleep_queue = nullptr;
        sched_enqueue(thread);
    }
}

// Arm a periodic timer for its next time to come. How many times it missed by
// now.
static uint64_t rearm(struct ktimer *timer, uint64_t now) {
    uint64_t next = timer->expires_at + timer->interval;
    uint64_t missed = 0;
    if (next <= now) { // fell behind
        missed = (now - next) / timer->interval + 1;
        next += missed * timer->interval;
    }
    timer->follows_real = false;
    arm(timer, next);
    return missed;
}

static void add_overruns(struct ktimer *timer, uint64_t count) {
    uint64_t total = timer->overrun + count;
    timer->overrun = total > INT32_MAX ? INT32_MAX : total;
}

static void send_timer_signal(struct ktimer *timer) {
    // The last one is not taken yet: only count this one
    if (timer->pending) {
        add_overruns(timer, 1);
        return;
    }

    // To one thread: only while it lives, in the same process
    struct proc *proc = timer->proc;
    struct thread *thread =
        timer->tid ? proc_find_thread_locked(timer->tid) : nullptr;
    if (timer->tid && (!thread || thread->proc != proc)) {
        return;
    }

    // An itimer: just the signal
    struct siginfo info = {.si_signo = timer->signo, .si_code = timer->code};
    if (timer->code != SI_TIMER) {
        signal_send_info_locked(proc, &info);
        return;
    }

    // A POSIX timer: which one, and its value; see whether the signal was
    // queued
    info.pid = timer->id; // si_timerid
    info.value = timer->value;
    int result = thread ? signal_send_thread_locked(thread, &info)
                        : signal_send_info_locked(proc, &info);
    timer->pending = result == 1;
}

static void fire_timer(struct ktimer *timer, uint64_t now) {
    // A sleeper: wake it
    if (timer->kind == KTIMER_WAKE) {
        wake_sleeper(timer->thread);
        return;
    }

    // Send its signal
    if (timer->notify && timer->proc->state == PROC_ALIVE) {
        send_timer_signal(timer);
    }

    // Periodic: arm it again; the times it missed were overruns too
    if (timer->interval) {
        uint64_t missed = rearm(timer, now);
        if (timer->pending) {
            add_overruns(timer, missed);
        }
    }
}

// The timer's signal was taken: report and reset the overrun.
void time_take_timer_signal(struct proc *proc, struct siginfo *info) {
    int id = info->pid;
    if (id >= 0 && id < TIMER_MAX && proc->timers[id]) {
        struct ktimer *timer = proc->timers[id];
        info->uid = timer->overrun; // si_overrun
        timer->last_overrun = timer->overrun;
        timer->overrun = 0;
        timer->pending = false;
    }
}

static void count_itimer(struct proc *proc, int which, int sig) {
    uint64_t *left = &proc->itimer_left[which];
    if (!*left) {
        return;
    }
    if (*left > TICK_NS) {
        *left -= TICK_NS;
        return;
    }
    *left = proc->itimer_interval[which];
    signal_send_locked(proc, sig);
}

// RLIMIT_CPU: SIGXCPU each second past the soft limit, SIGKILL at the hard.
static void check_cpu_limit(struct proc *proc) {
    uint64_t total_ticks =
        proc->cputime.user_ticks + proc->cputime.system_ticks;
    if (total_ticks % TICK_HZ) {
        return;
    }
    uint64_t seconds = total_ticks / TICK_HZ;
    if (seconds >= proc->limits[RLIMIT_CPU].max) {
        signal_send_locked(proc, SIGKILL);
    } else if (seconds >= proc->limits[RLIMIT_CPU].cur) {
        signal_send_locked(proc, SIGXCPU);
    }
}

void time_handle_tick(bool user) {
    // Fire the timers due
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    uint64_t now = time_get_mono();
    while (armed_timers && armed_timers->expires_at <= now) {
        struct ktimer *timer = armed_timers;
        armed_timers = timer->next;
        timer->armed = false;
        fire_timer(timer, now);
    }

    // Count CPU time; run the itimers
    struct proc *proc = curthread ? curthread->proc : nullptr;
    if (proc) {
        if (user) {
            proc->cputime.user_ticks++;
            curthread->cputime.user_ticks++;
            count_itimer(proc, ITIMER_VIRTUAL, SIGVTALRM);
        } else {
            proc->cputime.system_ticks++;
            curthread->cputime.system_ticks++;
        }
        count_itimer(proc, ITIMER_PROF, SIGPROF);
        check_cpu_limit(proc);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
}

int sleep_until(struct waitq *wait_queue, uint64_t deadline) {
    // Put a timer on the stack; use a queue of our own
    struct thread *thread = curthread;
    struct ktimer timer = {.kind = KTIMER_WAKE, .thread = thread};
    struct waitq own_queue;
    if (!wait_queue) {
        waitq_init(&own_queue);
        wait_queue = &own_queue;
    }

    // Too late already?
    if (deadline <= time_get_mono()) {
        return -ETIMEDOUT;
    }

    // Arm it and sleep
    thread->timed_out = false;
    arm(&timer, deadline);
    int err = waitq_sleep_intr(wait_queue);

    // Woken: disarm it
    disarm(&timer);
    return thread->timed_out ? -ETIMEDOUT : err;
}

static uint64_t real_to_mono(int64_t real) {
    int64_t mono = real - real_offset;
    return mono < 0 ? 0 : mono;
}

// Absolute CLOCK_REALTIME times follow the clock when it is set.
static void move_real_timers() {
    // Take off the list the timers set by the wall clock
    struct ktimer *moved = nullptr;
    for (struct ktimer **link = &armed_timers; *link;) {
        struct ktimer *timer = *link;
        if (timer->follows_real) {
            *link = timer->next; // off the list, to go back in at its new time
            timer->next = moved;
            moved = timer;
            timer->armed = false;
            continue;
        }
        link = &timer->next;
    }

    // Put them back at their new times
    while (moved) {
        struct ktimer *timer = moved;
        moved = timer->next;
        arm(timer, real_to_mono(timer->real_expires_at));
    }
}

long sys_clock_settime(long clock, const struct k_timespec *user_ts) {
    // Read the new time; may we?
    if (clock != CLOCK_REALTIME) {
        return -EINVAL;
    }
    int64_t ns;
    int err = copy_timespec_in(user_ts, &ns);
    if (err) {
        return err;
    }
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }

    // Move the wall clock, and its timers
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    real_offset = ns - (int64_t)time_get_mono();
    move_real_timers();
    spin_unlock_irqrestore(&sched_lock, flags);
    return 0;
}

// --- sleeping ----------------------------------------------------------------

static long sleep_for(int64_t ns, struct k_timespec *user_remaining) {
    // Work out the deadline; run again after a stop, keep the first one
    struct thread *thread = curthread;
    uint64_t deadline = thread->sleep_deadline;
    if (!deadline) {
        deadline = time_get_mono() + (uint64_t)ns;
    }
    thread->sleep_deadline = 0;

    // Sleep until then
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int err;
    while ((err = sleep_until(nullptr, deadline)) == 0) {
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Cut short: what was left
    if (err == -EINTR) {
        uint64_t now = time_get_mono();
        if (user_remaining &&
            copy_timespec_out(user_remaining,
                              now < deadline ? deadline - now : 0) != 0) {
            return -EFAULT;
        }
        thread->sleep_deadline = deadline;
        // EINTR once a handler runs, even with SA_RESTART
        return -ERESTARTNOHAND;
    }
    return 0;
}

long sys_nanosleep(const struct k_timespec *user_request,
                   struct k_timespec *user_remaining) {
    int64_t ns;
    int err = copy_timespec_in(user_request, &ns);
    return err ? err : sleep_for(ns, user_remaining);
}

long sys_clock_nanosleep(long clock, long timer_flags,
                         const struct k_timespec *user_request,
                         struct k_timespec *user_remaining) {
    // Check the clock; read the time
    int64_t ns, now;
    int err = clock_read(clock, &now);
    if (err) {
        return err;
    }
    if (is_cpu_clock(clock)) {
        return clock == CLOCK_THREAD_CPUTIME_ID ? -EINVAL : -EOPNOTSUPP;
    }
    if ((err = copy_timespec_in(user_request, &ns)) != 0) {
        return err;
    }
    if (!(timer_flags & TIMER_ABSTIME)) {
        return sleep_for(ns, user_remaining);
    }

    // Sleep until that time by that clock
    struct ktimer timer = {.kind = KTIMER_WAKE,
                           .thread = curthread,
                           .follows_real = clock == CLOCK_REALTIME,
                           .real_expires_at = ns};
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct waitq wait_queue;
    waitq_init(&wait_queue);
    while (!err) {
        uint64_t expires_at = timer.follows_real ? real_to_mono(ns) : ns;
        if (expires_at <= time_get_mono()) {
            break;
        }
        curthread->timed_out = false;
        arm(&timer, expires_at);
        err = waitq_sleep_intr(&wait_queue);
        disarm(&timer);
        if (curthread->timed_out) {
            err = 0; // the clock may have moved back: check again
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err == -EINTR ? -ERESTARTNOHAND : 0;
}

// --- itimers and alarm -------------------------------------------------------

struct k_timeval {
    int64_t sec, usec;
};

struct k_itimerval {
    struct k_timeval interval, value;
};

static bool is_valid_timeval(struct k_timeval tv) {
    return tv.sec >= 0 && tv.usec >= 0 && tv.usec < 1000000;
}

// As timespec_to_ns, no further than INT64_MAX.
static uint64_t timeval_to_ns(struct k_timeval tv) {
    return tv.sec > INT64_MAX / NSEC - 1
               ? INT64_MAX
               : (uint64_t)tv.sec * NSEC + (uint64_t)tv.usec * 1000;
}

static struct k_timeval ns_to_timeval(uint64_t ns) {
    // Rounded up, so a timer still running never reads as 0.
    uint64_t microseconds = (ns + 999) / 1000;
    return (struct k_timeval){microseconds / 1000000, microseconds % 1000000};
}

// Until it goes off, in ns; 0 for one not armed. One due at any moment still
// has 1 left.
static uint64_t get_time_left(const struct ktimer *timer) {
    if (!timer->armed) {
        return 0;
    }
    uint64_t now = time_get_mono();
    return timer->expires_at > now ? timer->expires_at - now : 1;
}

static void read_itimer(struct proc *proc, int which, struct k_itimerval *out) {
    uint64_t left = 0, interval = 0;
    if (which == ITIMER_REAL) {
        struct ktimer *timer = proc->itimer_real;
        if (timer && timer->armed) {
            left = get_time_left(timer);
            interval = timer->interval;
        }
    } else {
        left = proc->itimer_left[which];
        interval = proc->itimer_interval[which];
    }
    out->value = ns_to_timeval(left);
    out->interval = ns_to_timeval(interval);
}

long sys_getitimer(long which, void *user_current) {
    if (which < ITIMER_REAL || which > ITIMER_PROF) {
        return -EINVAL;
    }
    struct k_itimerval current;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    read_itimer(curproc(), which, &current);
    spin_unlock_irqrestore(&sched_lock, flags);
    return copy_to_user(user_current, &current, sizeof(current));
}

// ITIMER_REAL's timer, made the first time it is set.
static int make_itimer_real(struct proc *proc) {
    if (proc->itimer_real) {
        return 0;
    }
    struct ktimer *timer = kmalloc(sizeof(*timer));
    if (!timer) {
        return -ENOMEM;
    }
    *timer = (struct ktimer){.kind = KTIMER_SIGNAL,
                             .proc = proc,
                             .signo = SIGALRM,
                             .code = SI_KERNEL,
                             .notify = true};

    // Another thread may have made one meanwhile
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    bool first = !proc->itimer_real;
    if (first) {
        proc->itimer_real = timer;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!first) {
        kfree(timer);
    }
    return 0;
}

static void set_itimer(struct proc *proc, int which,
                       const struct k_itimerval *new_value) {
    uint64_t value = timeval_to_ns(new_value->value);
    uint64_t interval = timeval_to_ns(new_value->interval);
    if (which != ITIMER_REAL) {
        proc->itimer_left[which] = value;
        proc->itimer_interval[which] = value ? interval : 0;
        return;
    }
    struct ktimer *timer = proc->itimer_real;
    disarm(timer);
    timer->interval = interval;
    if (value) {
        arm(timer, time_get_mono() + value);
    }
}

long sys_setitimer(long which, const void *user_new, void *user_old) {
    // Copy the new value in, and check it
    struct k_itimerval new_value = {0}, old_value;
    if (which < ITIMER_REAL || which > ITIMER_PROF) {
        return -EINVAL;
    }
    if (user_new &&
        copy_from_user(&new_value, user_new, sizeof(new_value)) != 0) {
        return -EFAULT;
    }
    if (!is_valid_timeval(new_value.value) ||
        !is_valid_timeval(new_value.interval)) {
        return -EINVAL;
    }

    // Make ITIMER_REAL's timer, the first time
    struct proc *proc = curproc();
    if (which == ITIMER_REAL && make_itimer_real(proc) != 0) {
        return -ENOMEM;
    }

    // Get the old value; set the new one
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    read_itimer(proc, which, &old_value);
    if (user_new) {
        set_itimer(proc, which, &new_value);
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Copy the old one to the user
    return user_old ? copy_to_user(user_old, &old_value, sizeof(old_value)) : 0;
}

// --- POSIX timers ------------------------------------------------------------

#define SIGEV_SIGNAL    0
#define SIGEV_NONE      1
#define SIGEV_THREAD_ID 4 // Linux's: what the thread library's timers use

struct k_sigevent {
    uint64_t value;
    int32_t signo, notify;
    int32_t pad[12];
};

struct k_itimerspec {
    struct k_timespec interval, value;
};

static bool is_own_thread(int tid) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct thread *thread = proc_find_thread_locked(tid);
    bool is_own = thread && thread->proc == curproc();
    spin_unlock_irqrestore(&sched_lock, flags);
    return is_own;
}

long sys_timer_create(long clock, const void *user_event, int *user_id) {
    // Check the clock has timers
    int64_t now;
    int err = clock_read(clock, &now);
    if (err) {
        return err;
    }
    if (is_cpu_clock(clock)) {
        return -EOPNOTSUPP; // no timers on CPU time yet
    }

    // Read how it tells: a signal, or nothing
    struct k_sigevent event = {.signo = SIGALRM, .notify = SIGEV_SIGNAL};
    if (user_event && copy_from_user(&event, user_event, sizeof(event)) != 0) {
        return -EFAULT;
    }
    bool signals =
        event.notify == SIGEV_SIGNAL || event.notify == SIGEV_THREAD_ID;
    if ((!signals && event.notify != SIGEV_NONE) ||
        (signals && (event.signo <= 0 || event.signo >= NSIG))) {
        return -EINVAL; // SIGEV_THREAD is the thread library's to build
    }

    // To one thread: one of our own only
    int tid = 0;
    if (event.notify == SIGEV_THREAD_ID) {
        tid = event.pad[0];
        if (!is_own_thread(tid)) {
            return -EINVAL;
        }
    }

    // Find a free id
    struct ktimer *timer = kmalloc(sizeof(*timer));
    if (!timer) {
        return -ENOMEM;
    }
    struct proc *proc = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int id = 0;
    while (id < TIMER_MAX && proc->timers[id]) {
        id++;
    }
    if (id == TIMER_MAX) {
        spin_unlock_irqrestore(&sched_lock, flags);
        kfree(timer);
        return -EAGAIN;
    }

    // Fill it in; the id to the user
    *timer = (struct ktimer){.kind = KTIMER_SIGNAL,
                             .proc = proc,
                             .clock = clock,
                             .signo = event.signo,
                             .code = SI_TIMER,
                             .id = id,
                             .notify = signals,
                             .tid = tid,
                             .value = user_event ? event.value : id};
    proc->timers[id] = timer;
    spin_unlock_irqrestore(&sched_lock, flags);
    if (copy_to_user(user_id, &id, sizeof(id)) != 0) {
        sys_timer_delete(id);
        return -EFAULT;
    }
    return 0;
}

static struct ktimer *find_timer(long id) {
    struct proc *proc = curproc();
    return id >= 0 && id < TIMER_MAX ? proc->timers[id] : nullptr;
}

static void read_timer(struct ktimer *timer, struct k_itimerspec *out) {
    int64_t left = get_time_left(timer);
    *out = (struct k_itimerspec){
        {(int64_t)timer->interval / NSEC, (int64_t)timer->interval % NSEC},
        {left / NSEC, left % NSEC}};
}

// Give the timer a new value and interval; a value of 0 leaves it off.
static void set_timer(struct ktimer *timer,
                      const struct k_itimerspec *new_value, long timer_flags) {
    // Disarm it; set the new value and interval
    disarm(timer);
    int64_t value = timespec_to_ns(new_value->value);
    timer->interval = timespec_to_ns(new_value->interval);
    timer->follows_real = false;

    // Arm it: relative, or absolute on its clock
    if (value) {
        uint64_t expires_at;
        if (!(timer_flags & TIMER_ABSTIME)) {
            expires_at = time_get_mono() + (uint64_t)value;
        } else if (timer->clock == CLOCK_REALTIME) {
            timer->follows_real = true;
            timer->real_expires_at = value;
            expires_at = real_to_mono(value);
        } else {
            expires_at = value;
        }
        arm(timer, expires_at); // a time already past fires at the next tick
    }
}

long sys_timer_settime(long id, long timer_flags, const void *user_new,
                       void *user_old) {
    // Copy the new value in, and check it
    struct k_itimerspec new_value, old_value;
    if (copy_from_user(&new_value, user_new, sizeof(new_value)) != 0) {
        return -EFAULT;
    }
    if (!is_valid_timespec(new_value.value) ||
        !is_valid_timespec(new_value.interval)) {
        return -EINVAL;
    }

    // Find the timer; read its old value; set the new one
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct ktimer *timer = find_timer(id);
    if (!timer) {
        spin_unlock_irqrestore(&sched_lock, flags);
        return -EINVAL;
    }
    read_timer(timer, &old_value);

    set_timer(timer, &new_value, timer_flags);
    spin_unlock_irqrestore(&sched_lock, flags);
    return user_old ? copy_to_user(user_old, &old_value, sizeof(old_value)) : 0;
}

long sys_timer_gettime(long id, void *user_current) {
    struct k_itimerspec current;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct ktimer *timer = find_timer(id);
    if (timer) {
        read_timer(timer, &current);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return !timer ? -EINVAL
                  : copy_to_user(user_current, &current, sizeof(current));
}

long sys_timer_getoverrun(long id) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct ktimer *timer = find_timer(id);
    long overruns = timer ? timer->last_overrun : -EINVAL;
    spin_unlock_irqrestore(&sched_lock, flags);
    return overruns;
}

long sys_timer_delete(long id) {
    struct proc *proc = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct ktimer *timer = find_timer(id);
    if (timer) {
        disarm(timer);
        proc->timers[id] = nullptr;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    kfree(timer);
    return timer ? 0 : -EINVAL;
}

// --- process lifetimes -------------------------------------------------------

static void drop_timers(struct proc *proc) {
    for (int i = 0; i < TIMER_MAX; i++) {
        if (proc->timers[i]) {
            disarm(proc->timers[i]);
            kfree(proc->timers[i]);
            proc->timers[i] = nullptr;
        }
    }
}

// A child starts with no timers and no time used.
void time_init_child(struct proc *child) {
    child->itimer_real = nullptr;
    for (int i = 0; i < 3; i++) {
        child->itimer_left[i] = child->itimer_interval[i] = 0;
    }
    for (int i = 0; i < TIMER_MAX; i++) {
        child->timers[i] = nullptr;
    }
    child->cputime = (struct cputime){0};
    child->child_user_ns = child->child_system_ns = 0;
}

// POSIX timers go; alarm and the itimers carry on.
void time_drop_timers(struct proc *proc) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    drop_timers(proc);
    spin_unlock_irqrestore(&sched_lock, flags);
}

void time_drop_all_timers(struct proc *proc) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    drop_timers(proc);
    if (proc->itimer_real) {
        disarm(proc->itimer_real);
        kfree(proc->itimer_real);
        proc->itimer_real = nullptr;
    }
    proc->itimer_left[ITIMER_VIRTUAL] = 0;
    proc->itimer_left[ITIMER_PROF] = 0;
    spin_unlock_irqrestore(&sched_lock, flags);
}

// Bring cputime up to total ns. How long it ran is known exactly, but where
// only from the ticks: share it out as they fell. Neither part goes back,
// though their proportion may change.
static void settle_cputime(struct cputime *cputime, uint64_t total_ns) {
    if (total_ns <= cputime->user_ns + cputime->system_ns) {
        return;
    }

    // The kernel's part: total_ns * system_ticks / all_ticks, the product kept
    // within 64 bits
    uint64_t system_ticks = cputime->system_ticks,
             all_ticks = cputime->user_ticks + system_ticks;
    for (; all_ticks >> 32; all_ticks >>= 1) {
        system_ticks >>= 1;
    }
    uint64_t system_ns =
        all_ticks ? total_ns / all_ticks * system_ticks +
                        total_ns % all_ticks * system_ticks / all_ticks
                  : 0;

    // No less than before, nor so much that the user's part would be less
    if (system_ns > total_ns - cputime->user_ns) {
        system_ns = total_ns - cputime->user_ns;
    }
    if (system_ns < cputime->system_ns) {
        system_ns = cputime->system_ns;
    }
    cputime->system_ns = system_ns;
    cputime->user_ns = total_ns - system_ns;
}

// sched_lock held: a waited-for child's times become the parent's.
void time_add_child_times(struct proc *parent, struct proc *child) {
    settle_cputime(&child->cputime, get_proc_cpu(child));
    parent->child_user_ns += child->cputime.user_ns + child->child_user_ns;
    parent->child_system_ns +=
        child->cputime.system_ns + child->child_system_ns;
}

// --- accounting --------------------------------------------------------------

#define CLK_TCK 100 // what times() and sysconf count in

long sys_times(void *user_times) {
    // Read them in ns
    struct proc *proc = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    settle_cputime(&proc->cputime, get_proc_cpu(proc));
    int64_t times[4] = {proc->cputime.user_ns, proc->cputime.system_ns,
                        proc->child_user_ns, proc->child_system_ns};
    spin_unlock_irqrestore(&sched_lock, flags);

    // Write them out in 1/100 s
    for (int i = 0; i < 4; i++) {
        times[i] /= NSEC / CLK_TCK;
    }
    if (user_times && copy_to_user(user_times, times, sizeof(times)) != 0) {
        return -EFAULT;
    }
    return time_get_mono() / (NSEC / CLK_TCK);
}

// struct rusage: two timevals, then fourteen longs nobody counts yet.
struct k_rusage {
    struct k_timeval utime, stime;
    int64_t rest[14];
};

// sched_lock held: a process's time and its waited-for children's, as wait
// tells it.
void time_fill_rusage(struct proc *proc, void *out) {
    settle_cputime(&proc->cputime, get_proc_cpu(proc));
    *(struct k_rusage *)out = (struct k_rusage){
        .utime = ns_to_timeval(proc->cputime.user_ns + proc->child_user_ns),
        .stime =
            ns_to_timeval(proc->cputime.system_ns + proc->child_system_ns)};
}

#define RUSAGE_SELF     0
#define RUSAGE_CHILDREN (-1)
#define RUSAGE_THREAD   1

long sys_getrusage(long who, void *user_rusage) {
    if (who != RUSAGE_SELF && who != RUSAGE_CHILDREN && who != RUSAGE_THREAD) {
        return -EINVAL;
    }

    // Read the times
    struct proc *proc = curproc();
    struct k_rusage rusage = {0};
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    if (who == RUSAGE_CHILDREN) {
        rusage.utime = ns_to_timeval(proc->child_user_ns);
        rusage.stime = ns_to_timeval(proc->child_system_ns);
    } else {
        struct cputime *cputime =
            who == RUSAGE_SELF ? &proc->cputime : &curthread->cputime;
        settle_cputime(cputime, who == RUSAGE_SELF ? get_proc_cpu(proc)
                                                   : get_thread_cpu(curthread));
        rusage.utime = ns_to_timeval(cputime->user_ns);
        rusage.stime = ns_to_timeval(cputime->system_ns);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return copy_to_user(user_rusage, &rusage, sizeof(rusage));
}
