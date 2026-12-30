#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <host.h>
#include <printf.h>
#include <proc.h>
#include <reboot.h>
#include <uaccess.h>
#include <vfs.h>

#include "cpufunc.h"

// The machine as a whole: its name, and its end.

#define NAME_SIZE 65

struct utsname {
    char sysname[NAME_SIZE], nodename[NAME_SIZE], release[NAME_SIZE];
    char version[NAME_SIZE], machine[NAME_SIZE], domainname[NAME_SIZE];
};

static char hostname[NAME_SIZE] = "orex";

static void copy_name(char *dest, const char *src) {
    size_t len = 0;
    for (; src[len] && len < NAME_SIZE - 1; len++) {
        dest[len] = src[len];
    }
    dest[len] = '\0';
}

long sys_uname(struct utsname *user_names) {
    struct utsname names = {0};
    copy_name(names.sysname, "orex");
    copy_name(names.nodename, hostname);
    copy_name(names.release, "0.1");
    copy_name(names.version, "#1 " __DATE__);
    copy_name(names.machine, MACHINE_NAME);
    copy_name(names.domainname, "(none)");
    return copy_to_user(user_names, &names, sizeof(names));
}

long sys_sethostname(const char *user_name, long len) {
    // Check
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    if (len < 0 || len >= NAME_SIZE) {
        return -EINVAL;
    }

    // Read the name whole first, then set it
    char name[NAME_SIZE];
    if (copy_from_user(name, user_name, len) != 0) {
        return -EFAULT;
    }
    name[len] = '\0';
    copy_name(hostname, name);
    return 0;
}

// Linux's numbers: the two that show a caller means it (any of four for the
// second),
#define REBOOT_MAGIC1  0xfee1deadu
#define REBOOT_MAGIC2A 672274793u
#define REBOOT_MAGIC2B 85072278u
#define REBOOT_MAGIC2C 369367448u
#define REBOOT_MAGIC2D 537993216u

// and the commands.
#define REBOOT_RESTART             0x01234567u
#define REBOOT_HALT                0xcdef0123u
#define REBOOT_POWEROFF            0x4321fedcu
#define REBOOT_CTRL_ALT_DELETE_ON  0x89abcdefu
#define REBOOT_CTRL_ALT_DELETE_OFF 0u

static bool is_magic(unsigned magic1, unsigned magic2) {
    return magic1 == REBOOT_MAGIC1 &&
           (magic2 == REBOOT_MAGIC2A || magic2 == REBOOT_MAGIC2B ||
            magic2 == REBOOT_MAGIC2C || magic2 == REBOOT_MAGIC2D);
}

// Root only; the filesystems are left clean, then it ends.
long sys_reboot(unsigned magic1, unsigned magic2, unsigned command) {
    // Allow root only, with the magic numbers
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    if (!is_magic(magic1, magic2)) {
        return -EINVAL;
    }

    // Check the command
    switch (command) {
    case REBOOT_CTRL_ALT_DELETE_ON:
    case REBOOT_CTRL_ALT_DELETE_OFF:
        // those keys do nothing here, so there is nothing to turn on or off
        return 0;
    case REBOOT_RESTART:
    case REBOOT_HALT:
    case REBOOT_POWEROFF:
        break;
    default:
        return -EINVAL;
    }

    // Sync; then restart, power off, or halt
    printf("\nreboot: syncing filesystems\n");
    vfs_shutdown();
    if (command == REBOOT_RESTART) {
        printf("reboot: restarting\n");
        machdep_reset();
    }
    if (command == REBOOT_POWEROFF) {
        printf("reboot: powering off\n");
        machdep_poweroff();
    }
    machdep_halt();
}
