#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <unistd.h>

int main() {
    struct passwd *pw = getpwnam("user");
    printf("user: uid %d, gid %d, home %s, shell %s\n", pw->pw_uid, pw->pw_gid,
           pw->pw_dir, pw->pw_shell);
    printf("uid 0 is %s, uid 4242 is %s\n", getpwuid(0)->pw_name,
           getpwuid(4242) ? "someone" : "nobody");
    printf("everyone:");
    setpwent();
    for (struct passwd *p; (p = getpwent());) {
        printf(" %s", p->pw_name);
    }
    endpwent();

    struct group *gr = getgrnam("wheel");
    printf("\nwheel: gid %d, with", gr->gr_gid);
    for (char **m = gr->gr_mem; *m; m++) {
        printf(" %s", *m);
    }
    gid_t list[16];
    int n = 16;
    getgrouplist("user", 1000, list, &n);
    printf("\nuser is in %d groups:", n);
    for (int i = 0; i < n; i++) {
        printf(" %s", getgrgid(list[i])->gr_name);
    }

    struct spwd *sp = getspnam("root");
    printf("\nroot's password hash is \"%s\", changed on day %ld\n",
           sp ? sp->sp_pwdp : "?", sp ? sp->sp_lstchg : -1L);
    printf("getlogin returns %s\n", getlogin());
    return 0;
}
