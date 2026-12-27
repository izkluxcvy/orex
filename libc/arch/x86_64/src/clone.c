#include <pthread_impl.h>

__asm__(".text\n"
        ".global __clone\n"
        ".type __clone,@function\n"
        "__clone:\n"
        "  and rsi, -16\n"
        "  sub rsi, 16\n"
        "  mov [rsi + 8], rcx\n" // arg
        "  mov [rsi], rdi\n"     // fn
        "  mov r10, [rsp + 8]\n" // ctid
        "  mov rdi, rdx\n"       // flags
        "  mov rdx, r8\n"        // ptid
        "  mov r8, r9\n"         // tls
        "  mov eax, 56\n"        // SYS_clone
        "  syscall\n"
        "  test eax, eax\n"
        "  jnz 1f\n"
        "  xor ebp, ebp\n"
        "  pop rax\n"
        "  pop rdi\n"
        "  call rax\n"
        "  mov edi, eax\n"
        "  mov rax, 60\n" // SYS_exit
        "  syscall\n"
        "  hlt\n"
        "1:\n"
        "  ret\n");

[[noreturn]] void __unmap_self(void *base, size_t size) {
    __asm__ __volatile__("mov eax, 11\n" // SYS_munmap
                         "syscall\n"
                         "xor edi, edi\n"
                         "mov eax, 60\n" // SYS_exit
                         "syscall"
                         :
                         : "D"(base), "S"(size)
                         : "rax", "rcx", "r11", "memory");
    __builtin_unreachable();
}
