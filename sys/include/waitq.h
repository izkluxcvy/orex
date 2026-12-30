#pragma once

struct thread;

struct waitq {
    struct thread *head;
    struct thread *tail;
};

void waitq_init(struct waitq *wait_queue);

// With sched_lock held, and held again on return: whoever wakes it must take
// the lock too.
void waitq_sleep(struct waitq *wait_queue);

// The same, but a timer or a signal may end the sleep: -EINTR for a signal, or
// if one is pending already.
int waitq_sleep_intr(struct waitq *wait_queue);

void waitq_remove(struct waitq *wait_queue, struct thread *thread);

void waitq_wakeup_one(struct waitq *wait_queue);
void waitq_wakeup_all(struct waitq *wait_queue);
