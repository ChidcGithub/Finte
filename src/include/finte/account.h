/* Multi-user account and session model.
 *
 * Accounts live in /etc/passwd and /etc/shadow on the mounted root. The
 * session identity is used by the shell and by processes it launches. */
#ifndef FINTE_ACCOUNT_H
#define FINTE_ACCOUNT_H

#include "finte/base.h"
#include "finte/disk.h"

#define FACCT_MAX_USERS 8

typedef struct facct_user {
    char name[32];
    uint32_t uid;
    uint32_t gid;
    char home[FDISK_PATH_MAX];
    char hash[65];
} facct_user_t;

/* Reset to the boot session (uid/gid 0, name root, home /root). */
void finte_account_reset(void);

/* Reload /etc/passwd and /etc/shadow from the mounted root. */
int finte_account_load(void);

/* Verify a password and switch the shell session. */
int finte_account_login(const char *name, const char *password);

/* POSIX-style access checks: 4 read, 2 write, 1 execute. */
int finte_account_check_path(const char *path, uint32_t access);
int finte_account_check_create(const char *path, int is_dir);
int finte_account_check_parent(const char *path, uint32_t access);
int finte_account_check_path_as(uint32_t uid, uint32_t gid,
                                const char *path, uint32_t access);
int finte_account_check_create_as(uint32_t uid, uint32_t gid,
                                  const char *path, int is_dir);

uint32_t finte_account_uid(void);
uint32_t finte_account_gid(void);
const char *finte_account_name(void);
const char *finte_account_home(void);
int finte_account_is_root(void);

#endif /* FINTE_ACCOUNT_H */
