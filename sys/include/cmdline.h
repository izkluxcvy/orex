#pragma once

// The loader's command line: words, each a flag ("ro") or key=value
// ("root=UUID=...").
void cmdline_init(const char *line);
const char *cmdline_get(); // all of it, for /proc/cmdline
// whether it is there; value in out
bool cmdline_find(const char *key, char *out, unsigned size);
