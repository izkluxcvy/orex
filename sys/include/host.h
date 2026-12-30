#pragma once

struct utsname;
long sys_uname(struct utsname *user_names);
long sys_sethostname(const char *user_name, long len);
long sys_reboot(unsigned magic1, unsigned magic2, unsigned command);
