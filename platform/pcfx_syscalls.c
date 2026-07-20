/* pcfx_syscalls.c — minimal newlib OS glue for the freestanding PC-FX target.
 *
 * newlib's reentrant stdio/POSIX shims bottom out in bare syscalls
 * (open/read/write/stat/...); -lsim only supplies _sbrk (the heap). We
 * provide the rest here. Adapted from doom-pcfx/platform/pcfx_syscalls.c
 * (write/read/lseek/close/isatty/getpid/kill/fstat, unchanged) plus
 * open/stat/unlink/mkdir, needed here because Wolf4SDL's wl_menu.c does
 * real (DOS-era) save-game and episode-detection file probing
 * (CP_SaveGame/CheckForEpisodes) that the ported code hasn't been stripped
 * of -- there is no filesystem on PC-FX, so every path below just reports
 * "doesn't exist" / "can't be created", which is what a from-scratch DOS
 * install with no save files already on disk would also report; callers
 * already handle that case (no save slots / no missing-episode files).
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>

int write(int fd, const char *buf, int len)
{
    (void)fd;
    (void)buf;
    return len;
}

int read(int fd, char *buf, int len)   { (void)fd; (void)buf; (void)len; return 0; }
int lseek(int fd, int off, int whence) { (void)fd; (void)off; (void)whence; return 0; }
int close(int fd)                      { (void)fd; return 0; }
int isatty(int fd)                     { (void)fd; return 1; }
int getpid(void)                       { return 1; }
int kill(int pid, int sig)             { (void)pid; (void)sig; errno = EINVAL; return -1; }

int fstat(int fd, struct stat *st)
{
    (void)fd;
    st->st_mode = S_IFCHR;
    return 0;
}

/* No filesystem: every path is reported missing/uncreatable. */
int open(const char *path, int flags, ...) { (void)path; (void)flags; errno = ENOENT; return -1; }
int stat(const char *path, struct stat *st) { (void)path; (void)st; errno = ENOENT; return -1; }
int unlink(const char *path)                { (void)path; errno = ENOENT; return -1; }
int mkdir(const char *path, mode_t mode)    { (void)path; (void)mode; errno = EACCES; return -1; }

/* _exit is provided by crt0.o. */
