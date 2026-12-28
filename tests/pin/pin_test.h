/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 *
 * Temporary files for the pin test programs.  Each run gets its own
 * backing file, in a directory named for the user and the build
 * directory, so runs at the same time, or from another build, never
 * share one.
 */

#ifndef LIBSLAX_TESTS_PIN_TEST_H
#define LIBSLAX_TESTS_PIN_TEST_H

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#ifndef PIN_TEST_BUILDDIR
#error "PIN_TEST_BUILDDIR must name the build directory"
#endif /* PIN_TEST_BUILDDIR */

static char pin_test_tmp_dir[PATH_MAX];
static char pin_test_tmp_path[PATH_MAX];
static int pin_test_tmp_dirfd = -1;

/*
 * Remove this run's temporary file and, if no other run is using it,
 * its directory; called at exit.  Each run holds a shared lock on the
 * directory, so getting an exclusive one means no run is left.
 */
static void
pin_test_tmp_cleanup (void)
{
    if (pin_test_tmp_path[0])
        (void) unlink(pin_test_tmp_path);

    if (pin_test_tmp_dirfd >= 0) {
        if (flock(pin_test_tmp_dirfd, LOCK_EX | LOCK_NB) == 0)
            (void) rmdir(pin_test_tmp_dir);
        (void) close(pin_test_tmp_dirfd);
        pin_test_tmp_dirfd = -1;
    }
}

/*
 * Return the name of this run's temporary file,
 * "/tmp/<user>-libslax-<inode>/<stem>.<pid>.<ext>", where inode is
 * the build directory's.  The directory is made if needed, and held
 * with a shared lock until exit; then the file is removed, and the
 * directory too if no other run holds it.  Call it once per run.
 */
static inline const char *
pin_test_tmp_file (const char *stem, const char *ext)
{
    struct stat st;
    if (stat(PIN_TEST_BUILDDIR, &st) < 0)
        err(1, "%s", PIN_TEST_BUILDDIR);

    const char *user = getenv("USER");
    if (user == NULL || *user == '\0') {
        struct passwd *pwp = getpwuid(getuid());
        user = pwp ? pwp->pw_name : "unknown";
    }

    char *dir = pin_test_tmp_dir;
    snprintf(dir, sizeof(pin_test_tmp_dir), "/tmp/%s-libslax-%llu",
             user, (unsigned long long) st.st_ino);

    /*
     * A run exiting may remove the directory between our mkdir and
     * our lock, so once locked, check that it's still the one at that
     * name, else start again.
     */
    for (;;) {
        if (mkdir(dir, 0700) < 0 && errno != EEXIST)
            err(1, "%s", dir);

        int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) {
            if (errno == ENOENT)
                continue;
            err(1, "%s", dir);
        }

        if (flock(fd, LOCK_SH) < 0)
            err(1, "%s: flock", dir);

        /* It's under /tmp, so make sure it's our own directory */
        struct stat fst, dst;
        if (fstat(fd, &fst) < 0)
            err(1, "%s", dir);
        if (fst.st_uid != getuid())
            errx(1, "%s: not a directory we own", dir);

        if (lstat(dir, &dst) == 0 && dst.st_dev == fst.st_dev
                && dst.st_ino == fst.st_ino) {
            pin_test_tmp_dirfd = fd;
            break;
        }

        (void) close(fd);
    }

    snprintf(pin_test_tmp_path, sizeof(pin_test_tmp_path), "%s/%s.%ld.%s",
             dir, stem, (long) getpid(), ext);
    atexit(pin_test_tmp_cleanup);

    return pin_test_tmp_path;
}

#endif /* LIBSLAX_TESTS_PIN_TEST_H */
