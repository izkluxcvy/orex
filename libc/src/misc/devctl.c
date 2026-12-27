#include <devctl.h>
#include <errno.h>
#include <sys/ioctl.h>

int posix_devctl(int fildes, int dcmd, void *__restrict dev_data_ptr,
                 size_t nbyte, int *__restrict dev_info_ptr) {
    (void)nbyte;
    int saved = errno;
    int r = ioctl(fildes, dcmd, dev_data_ptr);
    if (r < 0) {
        int e = errno;
        errno = saved;
        return e;
    }
    if (dev_info_ptr) {
        *dev_info_ptr = r;
    }
    return 0;
}
