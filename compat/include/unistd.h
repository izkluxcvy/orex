#pragma once

#include_next <unistd.h>

#include <sys/cdefs.h>

#include <sys/types.h>

int pledge(const char *promises, const char *execpromises);
int unveil(const char *path, const char *permissions);
void *setmode(const char *mode_str);
mode_t getmode(const void *set, mode_t mode);
int issetugid(void);
int getdtablesize(void);
int getpagesize(void);
#define vfork fork
int pathconfat(int fd, const char *path, int name, int flag);
int daemon(int nochdir, int noclose);
int closefrom(int fd);
extern int optreset;
