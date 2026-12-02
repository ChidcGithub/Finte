/* Filesystem permission validation. Run as root, inspect a root-owned file,
 * drop to uid/gid 1000, then prove that a write to the root-owned file is
 * denied while the 1000-owned file remains writable. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void)
{
    struct stat st;
    if (stat("/root-owned.txt", &st) != 0) {
        perror("stat root-owned");
        return 2;
    }
    int root_fd = open("/root-owned.txt", O_WRONLY);
    if (root_fd >= 0) {
        close(root_fd);
    }
    int root_uid = (int)st.st_uid;
    int root_mode = (int)(st.st_mode & 07777);
    long long root_mtime = (long long)st.st_mtime;

    int before_fd = open("/user-owned.txt", O_WRONLY);
    if (before_fd >= 0) {
        close(before_fd);
    }
    if (setgid(1000) != 0 || setuid(1000) != 0) {
        perror("setuid");
        return 3;
    }

    errno = 0;
    int denied_fd = open("/root-owned.txt", O_WRONLY);
    int denied_errno = errno;
    int denied = denied_fd < 0 && denied_errno == EACCES;
    if (denied_fd >= 0) {
        close(denied_fd);
    }

    int user_fd = open("/user-owned.txt", O_WRONLY);
    int user_write = user_fd >= 0;
    if (user_fd >= 0) {
        if (write(user_fd, "x", 1) != 1) {
            user_write = 0;
        }
        close(user_fd);
    }
    long long user_mtime = 0;
    if (stat("/user-owned.txt", &st) == 0) {
        user_mtime = (long long)st.st_mtime;
    }

    printf("perm uid=%d gid=%d owner=%d mode=%o mtime=%lld "
           "root_denied=%d user_write=%d user_mtime=%lld\n",
           (int)getuid(), (int)getgid(), root_uid, root_mode, root_mtime,
           denied, user_write, user_mtime);
    return denied && user_write && root_uid == 0 && root_mode == 0644 &&
                   user_mtime > 1700000001
               ? 0
               : 1;
}
