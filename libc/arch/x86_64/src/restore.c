__attribute__((naked)) void __restore_rt() {
    __asm__ __volatile__("mov eax, 15\n\t" // SYS_rt_sigreturn
                         "syscall");
}
