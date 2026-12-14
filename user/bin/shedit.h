#pragma once

char *vi_edit(const char *prompt, int *interrupted);

int sh_hist_count(void);
const char *sh_hist_get(int i);
int sh_hist_number(int i);
void sh_hist_add(const char *cmd);
const char *sh_alias_value(const char *name);
int sh_interrupted(void);
