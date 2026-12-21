#include <errno.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char SHADOW[4096] = "/etc/shadow";
static char TMP[4096] = "/etc/shadow.new";
static bool other_root;

static const char std64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789./";

static const char *hash_new(const char *pass) {
    unsigned char r[24];
    if (getentropy(r, sizeof(r)) != 0) {
        return nullptr;
    }
    char salt[64] = "$6$";
    size_t n = strlen(salt);
    for (int i = 0; i < 16; i++) {
        salt[n + i] = std64[r[i] % 64];
    }
    salt[n + 16] = '$';
    salt[n + 17] = '\0';
    return crypt(pass, salt);
}

static const char *hash_of(const struct passwd *pw) {
    if (!strcmp(pw->pw_passwd, "x")) {
        struct spwd *sp = getspnam(pw->pw_name);
        return sp ? sp->sp_pwdp : "*";
    }
    return pw->pw_passwd;
}

static int store(const char *user, const char *hash) {
    // Lock password file
    if (!other_root && lckpwdf() != 0) {
        fprintf(stderr, "passwd: password file is busy: %s\n", strerror(errno));
        return -1;
    }

    // Make tmp file
    umask(077);
    FILE *out = fopen(TMP, "w");
    if (!out) {
        perror(TMP);
        if (!other_root) {
            ulckpwdf();
        }
        return -1;
    }

    // Copy entries
    long today = (long)(time(nullptr) / 86400);
    bool found = false;
    FILE *in = fopen(SHADOW, "r");
    for (struct spwd *sp; in && (sp = fgetspent(in));) {
        struct spwd e = *sp;
        if (!strcmp(e.sp_namp, user)) {
            e.sp_pwdp = (char *)hash;
            e.sp_lstchg = today;
            found = true;
        }
        putspent(&e, out);
    }
    if (in) {
        fclose(in);
    }
    if (!found) {
        struct spwd e = {(char *)user, (char *)hash,     today, 0, 99999, 7, -1,
                         -1,           (unsigned long)-1};
        putspent(&e, out);
    }

    // Write to disk and rename
    bool err = fflush(out) || fsync(fileno(out)) || fclose(out);
    if (err || rename(TMP, SHADOW) != 0) {
        fprintf(stderr, "passwd: %s: %s\n", SHADOW, strerror(errno));
        unlink(TMP);
        if (!other_root) {
            ulckpwdf();
        }
        return -1;
    }

    // Unlock
    if (!other_root) {
        ulckpwdf();
    }
    return 0;
}

int main(int argc, char *argv[]) {
    int mode = 0;
    int c;
    bool from_stdin = false;
    const char *root = nullptr;
    while ((c = getopt(argc, argv, "dlusR:")) != -1) {
        if (c == '?') {
            fprintf(stderr, "usage: passwd [-d|-l|-u] [-s] [-R dir] [user]\n");
            return 2;
        } else if (c == 's') {
            from_stdin = true;
        } else if (c == 'R') {
            root = optarg;
        } else {
            mode = c;
        }
    }

    // Find whose
    uid_t me = getuid();
    if (me != 0 && (root || from_stdin)) {
        fprintf(stderr, "passwd: -R and -s are root only\n");
        return 1;
    }
    if (root) {
        other_root = true;
        snprintf(SHADOW, sizeof(SHADOW), "%s/etc/shadow", root);
        snprintf(TMP, sizeof(TMP), "%s/etc/shadow.new", root);
    }
    struct passwd *pw = optind < argc ? getpwnam(argv[optind]) : getpwuid(me);
    if (!pw) {
        fprintf(stderr, "passwd: %s: no such user\n",
                optind < argc ? argv[optind] : "?");
        return 1;
    }
    if (me != 0 && (pw->pw_uid != me || mode)) {
        fprintf(stderr, "passwd: permission denied\n");
        return 1;
    }

    // -d, -l, -u
    char user[64];
    snprintf(user, sizeof(user), "%s", pw->pw_name);
    char old[256];
    snprintf(old, sizeof(old), "%s", hash_of(pw));
    if (mode == 'd') {
        return store(user, "") ? 1 : 0;
    }
    if (mode == 'l' || mode == 'u') {
        const char *h = old;
        char buf[260];
        if (mode == 'l') {
            snprintf(buf, sizeof(buf), "!%s", h[0] == '!' ? h + 1 : h);
        } else {
            snprintf(buf, sizeof(buf), "%s", h[0] == '!' ? h + 1 : h);
        }
        return store(user, buf) ? 1 : 0;
    }

    // Ask for password
    printf("Changing the password of %s.\n", user);
    if (me != 0 && old[0]) {
        const char *typed = getpass("Old password: ");
        const char *h = typed ? crypt(typed, old) : nullptr;
        if (!h || strcmp(h, old)) {
            sleep(2);
            fprintf(stderr, "passwd: incorrect password\n");
            return 1;
        }
    }
    char first[128];
    if (from_stdin) {
        if (!fgets(first, sizeof(first), stdin)) {
            return 1;
        }
        first[strcspn(first, "\n")] = '\0';
        const char *h = first[0] ? hash_new(first) : nullptr;
        memset_explicit(first, 0, sizeof(first));
        return h && store(user, h) == 0 ? 0 : 1;
    }
    const char *p = getpass("New password: ");
    if (!p) {
        return 1;
    }
    snprintf(first, sizeof(first), "%s", p);
    if (!first[0]) {
        fprintf(stderr, "passwd: nopassword given; nothing changed\n");
        return 1;
    }
    p = getpass("Again: ");
    if (!p || strcmp(p, first)) {
        fprintf(stderr, "passwd: passwords do not match\n");
        return 1;
    }

    // Hash and store
    const char *h = hash_new(first);
    memset_explicit(first, 0, sizeof(first));
    if (!h || store(user, h) != 0) {
        return 1;
    }
    printf("passwd: done\n");
    return 0;
}
