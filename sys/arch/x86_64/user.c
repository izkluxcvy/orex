#include <stdint.h>

#include <cpu.h>
#include <errno.h>
#include <memcpy.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <thread.h>
#include <uaccess.h>
#include <vm.h>

#include "irq.h"
#include "msr.h"
#include "pmap.h"
#include "segment.h"
#include "switch.h"
#include "trap.h"
#include "user.h"

#define STR_(x) #x
#define STR(x)  STR_(x)

#define EFER_SCE     0x1
#define RFLAGS_IF    0x200
#define RFLAGS_TF    0x100
#define RFLAGS_DF    0x400
#define RFLAGS_USER  0x0dd5  // CF PF AF ZF SF TF DF OF
#define SYSCALL_MASK 0x47700 // TF, IF, DF, IOPL, NT, AC

void trap_common();
void trap_return();

// clang-format off
__attribute__((naked)) static void syscall_entry() {
    __asm__ __volatile__(
        "swapgs\n\t"
        "mov gs:[8], rsp\n\t"
        "mov rsp, gs:[0]\n\t"
        "push " STR(USER_DS) "\n\t"
        "push qword ptr gs:[8]\n\t"
        "push r11\n\t"
        "push " STR(USER_CS) "\n\t"
        "push rcx\n\t"
        "swapgs\n\t" // trap_common swaps again, seeing ring 3
        "push 0\n\t"
        "push " STR(TRAP_SYSCALL) "\n\t"
        "jmp trap_common");
}
// clang-format on

void syscall_init() {
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);
    wrmsr(MSR_STAR,
          ((uint64_t)(USER_DS - 8 - 3) << 48) | ((uint64_t)KERNEL_CS << 32));
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    wrmsr(MSR_FMASK, SYSCALL_MASK);

    wrmsr(MSR_KERNEL_GS_BASE, 0);
}

void context_set_kstack(uint64_t top) {
    tss_set_rsp0(top);
    curcpu()->kernel_rsp = top;
}

void context_set_tls(uint64_t base) { wrmsr(MSR_FS_BASE, base); }

#define CR0_MP         (1ULL << 1)
#define CR0_EM         (1ULL << 2)
#define CR0_TS         (1ULL << 3)
#define CR0_NE         (1ULL << 5)
#define CR4_OSFXSR     (1ULL << 9)
#define CR4_OSXMMEXCPT (1ULL << 10)
#define FXSAVE_MXCSR   24 // offsets into the fxsave area
#define FXSAVE_MASK    28

alignas(16) static uint8_t fpu_clean[512];
static uint32_t mxcsr_mask;

static void fxsave(void *area) {
    __asm__ __volatile__("fxsave64 [%0]" : : "r"(area) : "memory");
}

static void fxrstor(const void *area) {
    __asm__ __volatile__("fxrstor64 [%0]" : : "r"(area) : "memory");
}

// This CPU's control bits for it: every CPU's own.
void fpu_init_cpu() {
    uint64_t cr0, cr4;
    __asm__ __volatile__("mov %0, cr0" : "=r"(cr0));
    __asm__ __volatile__("mov %0, cr4" : "=r"(cr4));
    cr0 = (cr0 & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE;
    cr4 |= CR4_OSFXSR | CR4_OSXMMEXCPT;
    __asm__ __volatile__("mov cr0, %0" : : "r"(cr0));
    __asm__ __volatile__("mov cr4, %0" : : "r"(cr4));
}

void fpu_init() {
    fpu_init_cpu();
    uint32_t mxcsr = 0x1f80; // all exceptions masked, round to nearest
    __asm__ __volatile__("fninit\n\tldmxcsr %0" : : "m"(mxcsr));
    fxsave(fpu_clean);
    memcpy(&mxcsr_mask, fpu_clean + FXSAVE_MASK, sizeof(mxcsr_mask));
    if (!mxcsr_mask) {
        mxcsr_mask = 0xffbf; // the documented default
    }
}

void context_fpu_init(struct thread *thread) {
    memcpy(thread->fpu, fpu_clean, sizeof(thread->fpu));
}

void context_fpu_switch(struct thread *prev, struct thread *next) {
    if (prev->proc) {
        fxsave(prev->fpu);
    }
    if (next->proc) {
        fxrstor(next->fpu);
    }
}

// What came back from user memory: no bits that fxrstor would fault on.
static void clear_bad_mxcsr(uint8_t *area) {
    uint32_t mxcsr;
    memcpy(&mxcsr, area + FXSAVE_MXCSR, sizeof(mxcsr));
    mxcsr &= mxcsr_mask;
    memcpy(area + FXSAVE_MXCSR, &mxcsr, sizeof(mxcsr));
}

#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003

long sys_arch_prctl(long code, uintptr_t addr) {
    switch (code) {
    case ARCH_SET_FS:
        if (addr >= USER_TOP) {
            return -EPERM; // a kernel or non-canonical base
        }
        curthread->tls = addr;
        context_set_tls(addr);
        return 0;
    case ARCH_GET_FS:
        return copy_to_user((void *)addr, &curthread->tls, sizeof(uintptr_t));
    default:
        return -EINVAL;
    }
}

void usermode_enter(uint64_t rip, uint64_t rsp) {
    __asm__ __volatile__("cli\n\t"
                         "push %2\n\t"
                         "push %1\n\t"
                         "push %3\n\t"
                         "push %4\n\t"
                         "push %0\n\t"
                         "swapgs\n\t"
                         "iretq"
                         :
                         : "r"(rip), "r"(rsp), "i"(USER_DS), "i"(RFLAGS_IF),
                           "i"(USER_CS)
                         : "memory");
    __builtin_unreachable();
}

// Where a forked thread starts: out through the frame its parent came in by.
__attribute__((naked)) static void start_forked_thread() {
    __asm__ __volatile__("add rsp, 8\n\t" // to the frame
                         "call sched_unlock_new_thread\n\t"
                         "cli\n\t"
                         "jmp trap_return");
}

void context_setup_fork(struct thread *child) {
    uint8_t *top = (uint8_t *)child->stack + child->stack_size;
    struct trapframe *frame = (struct trapframe *)top - 1;

    *frame = *(struct trapframe *)curthread->frame;
    frame->rax = 0;
    child->rsp = context_init(frame, start_forked_thread);
    child->tls = curthread->tls;
    fxsave(child->fpu); // the parent's live state
}

// A thread of the same process: the caller's frame, on its own stack.
void context_setup_clone(struct thread *child, uintptr_t sp, uintptr_t tls,
                         bool set_tls) {
    context_setup_fork(child);
    struct trapframe *frame =
        (struct trapframe *)((uint8_t *)child->stack + child->stack_size) - 1;
    if (sp) {
        frame->rsp = sp;
    }
    if (set_tls) {
        child->tls = tls;
    }
}

// The syscall in progress returns into a new program instead.
void context_start_program(uint64_t rip, uint64_t rsp) {
    curthread->tls = 0;
    context_set_tls(0);
    fxrstor(fpu_clean);
    *(struct trapframe *)curthread->frame = (struct trapframe){
        .rip = rip,
        .cs = USER_CS,
        .rflags = RFLAGS_IF,
        .rsp = rsp,
        .ss = USER_DS,
    };
}

// Linux's rt_sigframe: the handler gets sig, &info and &uc.
struct sigcontext {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate; // where the fxsave image is, in user memory
    uint64_t reserved[8];
};

struct ucontext {
    uint64_t flags;
    uint64_t link;
    struct sigaltstack stack;
    struct sigcontext mc;
    uint64_t sigmask;
};

struct rt_sigframe {
    uint64_t pretcode; // the handler's return address
    struct ucontext uc;
    struct siginfo info;
};

static_assert(offsetof(struct ucontext, mc) == 40);
static_assert(offsetof(struct ucontext, sigmask) == 296);

bool frame_is_syscall(void *frame) {
    return ((struct trapframe *)frame)->vector == TRAP_SYSCALL;
}
long frame_get_retval(void *frame) { return ((struct trapframe *)frame)->rax; }
void frame_set_retval(void *frame, long value) {
    ((struct trapframe *)frame)->rax = value;
}

void frame_restart_syscall(void *frame, long nr) {
    struct trapframe *regs = frame;
    regs->rax = nr;
    regs->rip -= 2; // back onto the syscall instruction
}

uintptr_t frame_get_user_sp(void *frame) {
    return frame ? ((struct trapframe *)frame)->rsp : 0;
}
static bool is_on_stack(const struct sigaltstack *alt, uintptr_t sp) {
    return !(alt->flags & SS_DISABLE) && alt->size && sp >= alt->sp &&
           sp - alt->sp < alt->size;
}

int signal_frame_push(void *frame, const struct sigaction *act,
                      const struct siginfo *info, uint64_t blocked,
                      const struct sigaltstack *alt) {
    // Pick the stack: the one it is on, or the alternate
    struct trapframe *regs = frame;
    uintptr_t sp = regs->rsp - 128; // past the red zone
    bool on_alt = is_on_stack(alt, regs->rsp);
    if ((act->flags & SA_ONSTACK) && !(alt->flags & SS_DISABLE) && alt->size &&
        !on_alt) {
        sp = alt->sp + alt->size;
    }

    // Work out where the FPU state and the frame go
    alignas(16) uint8_t fpu[512];
    uintptr_t fpu_vaddr = (sp - sizeof(fpu)) & ~(uintptr_t)63;
    // rsp + 8 is 16-byte aligned at the handler's entry, as after a call.
    uintptr_t frame_vaddr =
        ((fpu_vaddr - sizeof(struct rt_sigframe)) & ~(uintptr_t)15) - 8;

    // This runs on the way out to user mode with interrupts off, where the
    // copies below cannot fault pages in; so they come in first.
    irq_enable();
    int err = vm_prefault(curthread->proc->vm, frame_vaddr, sp - frame_vaddr,
                          PROT_WRITE);
    (void)irq_save();
    if (err) {
        return -EFAULT;
    }

    // Fill in the frame
    fxsave(fpu);
    struct rt_sigframe user_frame = {
        .pretcode = act->restorer,
        .info = *info,
        .uc = {.stack = {.sp = alt->sp,
                         .size = alt->size,
                         .flags =
                             on_alt ? SS_ONSTACK : alt->flags & SS_DISABLE},
               .sigmask = blocked,
               .mc = {.r8 = regs->r8,
                      .r9 = regs->r9,
                      .r10 = regs->r10,
                      .r11 = regs->r11,
                      .r12 = regs->r12,
                      .r13 = regs->r13,
                      .r14 = regs->r14,
                      .r15 = regs->r15,
                      .rdi = regs->rdi,
                      .rsi = regs->rsi,
                      .rbp = regs->rbp,
                      .rbx = regs->rbx,
                      .rdx = regs->rdx,
                      .rax = regs->rax,
                      .rcx = regs->rcx,
                      .rsp = regs->rsp,
                      .rip = regs->rip,
                      .eflags = regs->rflags,
                      .cs = USER_CS,
                      .ss = USER_DS,
                      .err = regs->error_code,
                      .trapno = regs->vector,
                      .oldmask = blocked,
                      .cr2 = info->addr,
                      .fpstate = fpu_vaddr}},
    };

    // Copy both to the user stack
    if (copy_to_user((void *)fpu_vaddr, fpu, sizeof(fpu)) != 0 ||
        copy_to_user((void *)frame_vaddr, &user_frame, sizeof(user_frame)) !=
            0) {
        return -EFAULT;
    }

    // Go to the handler, not back to where the program was
    fxrstor(fpu_clean); // handlers start from a clean state
    regs->rip = act->handler;
    regs->rsp = frame_vaddr;
    regs->rdi = info->si_signo;
    regs->rsi = frame_vaddr + offsetof(struct rt_sigframe, info);
    regs->rdx = frame_vaddr + offsetof(struct rt_sigframe, uc);
    regs->rax = 0;
    regs->rflags &= ~(uint64_t)(RFLAGS_DF | RFLAGS_TF);
    return 0;
}

// Whatever the handler left in uc is what the program goes on with.
int signal_frame_pop(void *frame, uint64_t *blocked, struct sigaltstack *alt,
                     long *retval) {
    // Read uc; the handler's ret already popped pretcode, so rsp is at it
    struct trapframe *regs = frame;
    struct ucontext uc;
    if (copy_from_user(&uc, (void *)regs->rsp, sizeof(uc)) != 0) {
        return -EFAULT;
    }
    struct sigcontext *context = &uc.mc;
    if (context->rip >= USER_TOP || context->rsp >= USER_TOP) {
        return -EFAULT; // a bad rip or rsp would fault on iretq
    }

    // Put back the FPU state
    alignas(16) uint8_t fpu[512];
    if (context->fpstate) {
        if (copy_from_user(fpu, (void *)context->fpstate, sizeof(fpu)) != 0) {
            return -EFAULT;
        }
        clear_bad_mxcsr(fpu);
        fxrstor(fpu);
    } else {
        fxrstor(fpu_clean);
    }

    // Put back the registers; the rest go to the caller
    *regs = (struct trapframe){
        .r15 = context->r15,
        .r14 = context->r14,
        .r13 = context->r13,
        .r12 = context->r12,
        .r11 = context->r11,
        .r10 = context->r10,
        .r9 = context->r9,
        .r8 = context->r8,
        .rdi = context->rdi,
        .rsi = context->rsi,
        .rbp = context->rbp,
        .rbx = context->rbx,
        .rdx = context->rdx,
        .rcx = context->rcx,
        .rax = context->rax,
        .vector = TRAP_SYSCALL,
        .rip = context->rip,
        .cs = USER_CS,
        .rflags = (context->eflags & RFLAGS_USER) | RFLAGS_IF,
        .rsp = context->rsp,
        .ss = USER_DS,
    };
    *blocked = uc.sigmask;
    *alt = uc.stack;
    *retval = context->rax;
    return 0;
}
