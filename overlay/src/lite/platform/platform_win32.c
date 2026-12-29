/* Northstar GUI — Windows platform helpers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ns_platform.h"

#ifdef _WIN32
#include <windows.h>

void
ns_plat_process_init(void)
{
}

char *
ns_plat_self_exe_path(void)
{
    wchar_t buf[4096];
    DWORD n = GetModuleFileNameW(NULL, buf, (DWORD)G_N_ELEMENTS(buf));
    if (n > 0 && n < G_N_ELEMENTS(buf))
        return g_utf16_to_utf8((const gunichar2 *)buf, -1, NULL, NULL, NULL);
    return NULL;
}

int
ns_plat_open_external(const char *url, char **out_err)
{
    (void)url;
    if (out_err) *out_err = g_strdup("use lite_host Win32 path");
    return -1;
}

int
ns_plat_launch_process(const char *exe, const GPtrArray *args,
                       unsigned long *out_pid, char **out_err)
{
    (void)exe; (void)args; (void)out_pid;
    if (out_err) *out_err = g_strdup("use lite_host Win32 path");
    return -1;
}

#endif /* _WIN32 */
