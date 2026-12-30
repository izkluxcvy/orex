#include <stdint.h>

#include <acpi.h>
#include <blk.h>
#include <boot_info.h>
#include <cmdline.h>
#include <console.h>
#include <devfs.h>
#include <errno.h>
#include <ext2.h>
#include <ktime.h>
#include <machdep.h>
#include <memcmp.h>
#include <mm.h>
#include <panic.h>
#include <pci.h>
#include <printf.h>
#include <proc.h>
#include <procfs.h>
#include <ramfs.h>
#include <random.h>
#include <sched.h>
#include <thread.h>
#include <tmpfs.h>
#include <tty.h>
#include <vfs.h>
#include <virtio.h>

#include "pmap.h"

static bool is_same_string(const char *one, const char *other) {
    while (*one && *one == *other) {
        one++, other++;
    }
    return *one == *other;
}

// Whether root=wanted means this disk: by its UUID, or as vda3 or /dev/vda3.
static bool is_wanted_root(const char *wanted, const struct blkdev *dev,
                           const char *uuid) {
    if (memcmp(wanted, "UUID=", 5) == 0) {
        return is_same_string(wanted + 5, uuid);
    }
    return is_same_string(memcmp(wanted, "/dev/", 5) == 0 ? wanted + 5 : wanted,
                          dev->name);
}

// The ext2 that root= asks for, or without one (null) the first there is; null
// if there is none. It is read-only too when it was not cleanly unmounted:
// /etc/rc checks it, then makes it writable.
static struct fs *mount_root_disk(const char *wanted, bool read_only) {
    struct blkdev *dev;
    for (int i = 0; (dev = blk_get_device(i)); i++) {
        // Skip what is not ext2, or not the one
        char uuid[37];
        if (ext2_read_uuid(dev, uuid) != 0 ||
            (wanted && !is_wanted_root(wanted, dev, uuid))) {
            continue;
        }

        // Mount it
        bool is_protected = read_only || !ext2_is_clean(dev);
        struct fs *root = ext2_mount(dev, is_protected);
        if (root) {
            printf("main: root is ext2 on %s%s\n", dev->name,
                   is_protected ? " (read-only)" : "");
            return root;
        }
    }
    if (wanted) {
        printf("main: no root %s\n", wanted);
    }
    return nullptr;
}

// The loader's initrd.img as the root, or null.
static struct fs *mount_initrd(const struct boot_info *info) {
    if (!info->initrd_size) {
        printf("main: no disk to be the root\n");
        return nullptr;
    }
    struct fs *root =
        ramfs_create(phys_to_virt(info->initrd_base), info->initrd_size);
    printf("main: root is ramfs on initrd, %lu bytes\n", info->initrd_size);
    return root;
}

void kern_main(struct boot_info *boot_info) {
    // The loader's copy is reachable only through its identity map, which does
    // not last.
    struct boot_info info = *boot_info;

    // Start each part of the kernel, in order
    machdep_init();
    cmdline_init(info.cmdline);
    mm_init(&info);
    console_init(&info.framebuffer);
    sched_init();
    random_init();
    machdep_init_late();
    time_init();
    acpi_init(info.acpi_rsdp);

    pci_init();
    virtio_blk_init(); // first, so a virtio disk is the root if there is one
    virtio_rng_init();
    blk_scan_partitions();

    // Use the console the command line asks for
    char console[16];
    if (cmdline_find("console", console, sizeof console)) {
        tty_select_console(console);
    }

    // Mount the root filesystem: root=UUID=... or root=vda3 says which disk,
    // else the first ext2 there is, read-only with ro; root=ram is the initrd,
    // or the initramfs, whatever disks there are
    char wanted[64] = "";
    bool is_named = cmdline_find("root", wanted, sizeof wanted);
    bool read_only = cmdline_find("ro", nullptr, 0);
    bool is_ram = is_named && is_same_string(wanted, "ram");
    struct fs *root =
        is_ram ? nullptr
               : mount_root_disk(is_named ? wanted : nullptr, read_only);
    bool is_initramfs = !root;
    if (!root) {
        root = mount_initrd(&info);
    }
    if (!root || vfs_mount_root(root) != 0) {
        // nothing to run without one
        panic("main: cannot mount a root filesystem");
    }

    // Mount /dev, /dev/shm, /proc, /run and /tmp
    int err = vfs_mount("/dev", devfs_create());
    if (err) {
        printf("main: cannot mount devfs on /dev: %d\n", err);
    }
    if ((err = vfs_mount("/dev/shm", tmpfs_create(01777))) != 0) {
        printf("main: cannot mount tmpfs on /dev/shm: %d\n", err);
    }
    if ((err = vfs_mount("/proc", procfs_create())) != 0) {
        printf("main: cannot mount procfs on /proc: %d\n", err);
    }
    // What the running system writes, and nobody keeps: memory, where there is
    // a place for it.
    if ((err = vfs_mount("/run", tmpfs_create(0755))) != 0 && err != -ENOENT) {
        printf("main: cannot mount tmpfs on /run: %d\n", err);
    }
    // The initramfs is read-only: /tmp, which programs count on writing, is
    // memory.
    if (is_initramfs && (err = vfs_mount("/tmp", tmpfs_create(01777))) != 0) {
        printf("main: cannot mount tmpfs on /tmp: %d\n", err);
    }

    // Start the threads of the cache and the network
    blk_start_flusher();

    // Start init
    static const char *const argv[] = {"/bin/init", nullptr};
    static const char *const envp[] = {"PATH=/bin", nullptr};
    if (!proc_spawn("/bin/init", argv, envp)) {
        printf("main: cannot spawn init\n");
    }

    // Wait for children; init must not exit
    while (1) {
        int status;
        pid_t pid = proc_wait(-1, &status, WEXITED, nullptr, nullptr);
        if (pid < 0) {
            break;
        }
        if (status & 0x7f) {
            printf("main: pid %d terminated by signal %d\n", pid,
                   status & 0x7f);
        } else {
            printf("main: pid %d exited with status %d\n", pid,
                   (status >> 8) & 0xff);
        }
        if (pid == 1) {
            panic("main: init exited");
        }
    }
    panic("main: no init");
}
