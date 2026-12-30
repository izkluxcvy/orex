#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <proc.h>
#include <uaccess.h>

#define KEEP_ID ((uint32_t)-1) // "leave unchanged" for the set*id calls

static struct cred *get_own_cred() { return &curproc()->cred; }

static bool is_root() { return get_own_cred()->euid == 0; }

bool cred_is_in_group(const struct cred *cred, gid_t gid, bool use_real) {
    if (gid == (use_real ? cred->rgid : cred->egid)) {
        return true;
    }
    for (int i = 0; i < cred->group_count; i++) {
        if (cred->groups[i] == gid) {
            return true;
        }
    }
    return false;
}

long sys_getuid() { return get_own_cred()->ruid; }
long sys_geteuid() { return get_own_cred()->euid; }
long sys_getgid() { return get_own_cred()->rgid; }
long sys_getegid() { return get_own_cred()->egid; }

static bool is_one_of(uint32_t id, uint32_t real, uint32_t effective,
                      uint32_t saved) {
    return id == real || id == effective || id == saved;
}

static void set_unless_kept(uint32_t *id, long new_id) {
    if ((uint32_t)new_id != KEEP_ID) {
        *id = new_id;
    }
}

static long set_three_ids(uint32_t *real, uint32_t *effective, uint32_t *saved,
                          long new_real, long new_effective, long new_saved) {
    // Others than root may only pick from what they hold
    const long new_ids[] = {new_real, new_effective, new_saved};
    for (int i = 0; i < 3 && !is_root(); i++) {
        uint32_t new_id = new_ids[i];
        if (new_id != KEEP_ID &&
            !is_one_of(new_id, *real, *effective, *saved)) {
            return -EPERM;
        }
    }
    set_unless_kept(real, new_real);
    set_unless_kept(effective, new_effective);
    set_unless_kept(saved, new_saved);
    return 0;
}

long sys_setresuid(long ruid, long euid, long suid) {
    struct cred *cred = get_own_cred();
    return set_three_ids(&cred->ruid, &cred->euid, &cred->suid, ruid, euid,
                         suid);
}

long sys_setresgid(long rgid, long egid, long sgid) {
    struct cred *cred = get_own_cred();
    return set_three_ids(&cred->rgid, &cred->egid, &cred->sgid, rgid, egid,
                         sgid);
}

long sys_setuid(long uid) {
    struct cred *cred = get_own_cred();
    if ((uid_t)uid == KEEP_ID) {
        return -EINVAL; // -1 is nobody's id
    }
    if (is_root()) {
        cred->ruid = cred->euid = cred->suid = uid;
        return 0;
    }
    if ((uid_t)uid != cred->ruid && (uid_t)uid != cred->suid) {
        return -EPERM;
    }
    cred->euid = uid;
    return 0;
}

long sys_setgid(long gid) {
    struct cred *cred = get_own_cred();
    if ((gid_t)gid == KEEP_ID) {
        return -EINVAL;
    }
    if (is_root()) {
        cred->rgid = cred->egid = cred->sgid = gid;
        return 0;
    }
    if ((gid_t)gid != cred->rgid && (gid_t)gid != cred->sgid) {
        return -EPERM;
    }
    cred->egid = gid;
    return 0;
}

static long set_two_ids(uint32_t *real, uint32_t *effective, uint32_t *saved,
                        long new_real, long new_effective) {
    // Others than root may only pick from what they hold
    uint32_t old_real = *real;
    bool sets_real = (uint32_t)new_real != KEEP_ID;
    bool sets_effective = (uint32_t)new_effective != KEEP_ID;
    if (!is_root()) {
        if (sets_real && (uint32_t)new_real != *real &&
            (uint32_t)new_real != *effective) {
            return -EPERM;
        }
        if (sets_effective &&
            !is_one_of(new_effective, *real, *effective, *saved)) {
            return -EPERM;
        }
    }

    // Set them; the saved one follows
    set_unless_kept(real, new_real);
    set_unless_kept(effective, new_effective);
    if (sets_real || (sets_effective && *effective != old_real)) {
        *saved = *effective;
    }
    return 0;
}

long sys_setreuid(long ruid, long euid) {
    struct cred *cred = get_own_cred();
    return set_two_ids(&cred->ruid, &cred->euid, &cred->suid, ruid, euid);
}

long sys_setregid(long rgid, long egid) {
    struct cred *cred = get_own_cred();
    return set_two_ids(&cred->rgid, &cred->egid, &cred->sgid, rgid, egid);
}

static long copy_ids_to_user(uint32_t real, uint32_t effective, uint32_t saved,
                             uint32_t *user_real, uint32_t *user_effective,
                             uint32_t *user_saved) {
    int err = copy_to_user(user_real, &real, sizeof(real));
    if (!err) {
        err = copy_to_user(user_effective, &effective, sizeof(effective));
    }
    if (!err) {
        err = copy_to_user(user_saved, &saved, sizeof(saved));
    }
    return err;
}

long sys_getresuid(uid_t *user_real, uid_t *user_effective, uid_t *user_saved) {
    struct cred *cred = get_own_cred();
    return copy_ids_to_user(cred->ruid, cred->euid, cred->suid, user_real,
                            user_effective, user_saved);
}

long sys_getresgid(gid_t *user_real, gid_t *user_effective, gid_t *user_saved) {
    struct cred *cred = get_own_cred();
    return copy_ids_to_user(cred->rgid, cred->egid, cred->sgid, user_real,
                            user_effective, user_saved);
}

long sys_getgroups(long size, gid_t *user_groups) {
    struct cred *cred = get_own_cred();
    if (size == 0) {
        return cred->group_count;
    }
    if (size < cred->group_count) {
        return -EINVAL;
    }
    int err = copy_to_user(user_groups, cred->groups,
                           (size_t)cred->group_count * sizeof(gid_t));
    return err ? err : cred->group_count;
}

long sys_setgroups(long size, const gid_t *user_groups) {
    // Allow root only, and a sane size
    if (!is_root()) {
        return -EPERM;
    }
    if (size < 0 || size > NGROUPS_MAX) {
        return -EINVAL;
    }

    // Copy them in
    struct cred *cred = get_own_cred();
    gid_t groups[NGROUPS_MAX];
    if (size && copy_from_user(groups, user_groups,
                               (size_t)size * sizeof(gid_t)) != 0) {
        return -EFAULT;
    }
    for (long i = 0; i < size; i++) {
        cred->groups[i] = groups[i];
    }
    cred->group_count = size;
    return 0;
}
