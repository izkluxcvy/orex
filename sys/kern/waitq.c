#include <stdint.h>

#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <waitq.h>

void waitq_init(struct waitq *wait_queue) {
    wait_queue->head = nullptr;
    wait_queue->tail = nullptr;
}

void waitq_remove(struct waitq *wait_queue, struct thread *thread) {
    if (thread->prev) {
        thread->prev->next = thread->next;
    } else {
        wait_queue->head = thread->next;
    }
    if (thread->next) {
        thread->next->prev = thread->prev;
    } else {
        wait_queue->tail = thread->prev;
    }
    thread->next = nullptr;
    thread->prev = nullptr;
}

void waitq_sleep(struct waitq *wait_queue) {
    struct thread *thread = curthread;

    // Note where it sleeps, for ps
    if (!thread->sleep_queue) {
        thread->wchan = (uintptr_t)__builtin_return_address(0);
    }

    // Put it at the queue's tail
    thread->state = THREAD_BLOCKED;
    thread->next = nullptr;
    thread->prev = wait_queue->tail;

    if (wait_queue->tail) {
        wait_queue->tail->next = thread;
    } else {
        wait_queue->head = thread;
    }
    wait_queue->tail = thread;

    // Let others run until a wakeup
    schedule();
}

int waitq_sleep_intr(struct waitq *wait_queue) {
    if (signal_is_pending()) {
        return -EINTR;
    }
    curthread->sleep_queue = wait_queue;
    curthread->wchan = (uintptr_t)__builtin_return_address(0);
    waitq_sleep(wait_queue);
    curthread->sleep_queue = nullptr;
    return signal_is_pending() ? -EINTR : 0;
}

static struct thread *take_highest(struct waitq *wait_queue) {
    struct thread *best = wait_queue->head;
    if (!best) {
        return nullptr;
    }

    for (struct thread *thread = best->next; thread; thread = thread->next) {
        if (thread->priority > best->priority) {
            best = thread;
        }
    }

    waitq_remove(wait_queue, best);
    return best;
}

void waitq_wakeup_one(struct waitq *wait_queue) {
    struct thread *thread = take_highest(wait_queue);
    if (thread) {
        sched_enqueue(thread);
    }
}

void waitq_wakeup_all(struct waitq *wait_queue) {
    while (wait_queue->head) {
        struct thread *thread = wait_queue->head;
        waitq_remove(wait_queue, thread);
        sched_enqueue(thread);
    }
}
