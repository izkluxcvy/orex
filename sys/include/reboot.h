#pragma once

[[noreturn]] void machdep_halt();
[[noreturn]] void machdep_poweroff();
[[noreturn]] void machdep_reset();

long sys_reboot(unsigned long magic, unsigned long magic2, unsigned long cmd);
