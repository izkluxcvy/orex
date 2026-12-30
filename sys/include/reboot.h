#pragma once

// The end of a run: everything written and every filesystem left clean, then
// one of these.
[[noreturn]] void machdep_halt();
[[noreturn]] void machdep_poweroff();
[[noreturn]] void machdep_reset();
