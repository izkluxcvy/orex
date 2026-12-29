#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <ipc.h>
#include <kbuf.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memset.h>
#include <proc.h>
#include <sched.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>
#include <vobj.h>
#include <waitq.h>

#include "../mm/pmm.h"

#define SLOT_COUNT 256

#define SHMMAX (1ul << 40)
#define SEMMSL 250
#define SEMOPM 500
#define SEMVMX 32767
#define MSGMAX 8192
#define MSGMNB 16384

#define SHM_RDONLY 010000
#define SHM_RND    020000
#define SHM_REMAP  040000
#define SHM_EXEC   0100000
#define SHM_LOCK   11
#define SHM_UNLOCK 12

#define SEM_UNDO 0x1000
#define GETPID   11
#define GETVAL   12
#define GETALL   13
#define GETNCNT  14
#define GETZCNT  15
#define SETVAL   16
#define SETALL   17

#define MSG_NOERROR 010000
#define MSG_EXCEPT  020000
