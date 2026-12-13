#include <aio.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <ndbm.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

int main() {
    char buf[64] = {0};
    int fd = open("/etc/passwd", O_RDONLY);
    struct aiocb cb = {.aio_fildes = fd, .aio_buf = buf, .aio_nbytes = 29};
    aio_read(&cb);
    printf("aio_read started: %s\n",
           aio_error(&cb) == EINPROGRESS ? "in progress" : "done already");
    const struct aiocb *list[] = {&cb};
    aio_suspend(list, 1, nullptr);
    printf("then %zd bytes: %.29s\n", aio_return(&cb), buf);
    close(fd);

    DBM *db = dbm_open("/tmp/phone", O_RDWR | O_CREAT, 0644);
    const char *names[] = {"Alice", "Bob", "Charlie"};
    const char *nums[] = {"1234", "5678", "9012"};
    for (int i = 0; i < 3; i++) {
        dbm_store(db, (datum){(void *)names[i], strlen(names[i])},
                  (datum){(void *)nums[i], strlen(nums[i])}, DBM_REPLACE);
    }
    dbm_delete(db, (datum){(void *)"Bob", 3});
    dbm_close(db);
    db = dbm_open("/tmp/phone", O_RDONLY, 0);
    datum v = dbm_fetch(db, (datum){"Charlie", 7});
    printf("Charlie: %.*s; keys:\n", (int)v.dsize, (char *)v.dptr);
    for (datum k = dbm_firstkey(db); k.dptr; k = dbm_nextkey(db)) {
        printf(" %.*s", (int)k.dsize, (char *)k.dptr);
    }
    dbm_close(db);
    unlink("/tmp/phone.db");

    struct stat st;
    stat("/dev/console", &st);
    printf("\n/dev/console is device %u,%u; htobe32(1) = %#x\n",
           major(st.st_rdev), minor(st.st_rdev), htobe32(1));
    usleep(100000);
    return 0;
}
