#include <errno.h>
#include <pwd.h>
#include <string.h>
#include <unistd.h>

int getlogin_r(char *buf, size_t size) {
    struct passwd pw, *res;
    char tmp[512];
    int err = getpwuid_r(getuid(), &pw, tmp, sizeof(tmp), &res);
    if (err || !res) {
        return err ? err : ENXIO;
    }
    if (strlen(pw.pw_name) >= size) {
        return ERANGE;
    }
    strcpy(buf, pw.pw_name);
    return 0;
}

char *getlogin() {
    static char name[256];
    int err = getlogin_r(name, sizeof(name));
    if (err) {
        errno = err;
        return nullptr;
    }
    return name;
}
