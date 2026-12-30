// Every touch of user memory is this one rep movsb. A fault inside it that
// the page fault handler cannot resolve lands at __uaccess_fixup, which
// returns what was left, instead of taking the kernel down.
__asm__(".text\n"
        ".global __uaccess_copy\n"
        ".type __uaccess_copy,@function\n"
        "__uaccess_copy:\n"
        "  mov rcx, rdx\n"
        ".global __uaccess_begin\n"
        "__uaccess_begin:\n"
        "  rep movsb\n"
        ".global __uaccess_end\n"
        "__uaccess_end:\n"
        "  xor eax, eax\n"
        "  ret\n"
        ".global __uaccess_fixup\n"
        "__uaccess_fixup:\n"
        "  mov rax, rcx\n"
        "  ret\n");
