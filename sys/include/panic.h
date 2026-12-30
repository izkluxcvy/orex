#pragma once

// The kernel cannot go on: the reason said, and the machine stopped.
[[noreturn]] void panic(const char *fmt, ...);
