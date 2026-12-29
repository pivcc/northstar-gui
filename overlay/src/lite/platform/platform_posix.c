/* Northstar GUI — POSIX (Linux / macOS) platform helpers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ns_platform.h"

#ifndef _WIN32

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char **environ;

void
ns_plat_process_init(void)
{
    /* Avoid terminating the host process on broken pipe during subprocess /
     * HTTP I/O on POSIX platforms. */
    signal(SIGPIPE, SIG_IGN);
}

char *
ns_plat_self_exe_path(void)
{
#ifdef __APPLE__
    uint32_t sz = 0;
    (void)_NSGetExecutablePath(NULL, &sz);
    if (sz == 0 || sz > 65536)
        return NULL;
    char *buf = (char *)g_malloc(sz + 1);
    if (_NSGetExecutablePath(buf, &sz) == 0) {
        buf[sz] = '\0';
        char *real = realpath(buf, NULL);
        g_free(buf);
        if (real) {
            char *out = g_strdup(real);
            free(real);
            return out;
        }
    } else {
        g_free(buf);
    }
    return NULL;
#else
    char *resolved = g_file_read_link("/proc/self/exe", NULL);
    return resolved;
#endif
}

int
ns_plat_open_external(const char *url, char **out_err)
{
    if (!url || !*url) {
        if (out_err) *out_err = g_strdup("empty URL");
        return -1;
    }
#ifdef __APPLE__
    const char *opener = "open";
#else
    const char *opener = "xdg-open";
#endif
    char *const argv[] = { (char *)opener, (char *)url, NULL };
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, opener, NULL, NULL, argv, environ);
    if (rc != 0) {
        if (out_err)
            *out_err = g_strdup_printf("%s failed: %s", opener, g_strerror(rc));
        return -1;
    }
    return 0;
}

int
ns_plat_launch_process(const char *exe, const GPtrArray *args,
                       unsigned long *out_pid, char **out_err)
{
    if (!exe || !*exe) {
        if (out_err) *out_err = g_strdup("empty executable path");
        return -1;
    }
    guint n_extra = args ? args->len : 0;
    char **argv = g_new0(char *, (gsize)n_extra + 2u);
    argv[0] = (char *)exe;
    for (guint i = 0; i < n_extra; i++)
        argv[i + 1] = (char *)g_ptr_array_index(args, i);
    argv[n_extra + 1] = NULL;

    pid_t pid = 0;
    int rc = posix_spawn(&pid, exe, NULL, NULL, argv, environ);
    g_free(argv);
    if (rc != 0) {
        if (out_err)
            *out_err = g_strdup_printf("posix_spawn failed: %s", g_strerror(rc));
        return -1;
    }
    if (out_pid)
        *out_pid = (unsigned long)pid;
    return 0;
}

#endif /* !_WIN32 */
