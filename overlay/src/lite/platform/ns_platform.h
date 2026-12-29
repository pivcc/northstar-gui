/* Northstar GUI — minimal cross-platform abstraction layer (PAL).
 *
 * Isolates OS-specific process, path, external URL opening and process launch
 * helpers so lite_app.c and lite_host.c stay clean across Windows, Linux and
 * macOS.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef NS_GUI_PLATFORM_H
#define NS_GUI_PLATFORM_H

#include <glib.h>

/* Upstream engine contract (referenced by upstream/src/net.c). */
const char *ns_app_self_exe(void);

/* One-time process setup (Linux: ignore SIGPIPE; Windows: no-op). */
void ns_plat_process_init(void);

/* Resolve current executable path as UTF-8 (caller frees with g_free). */
char *ns_plat_self_exe_path(void);

/* Open an already-validated http:// or https:// URL in the system browser.
 * Returns 0 on success, -1 on failure (sets *out_err if non-NULL). */
int ns_plat_open_external(const char *url, char **out_err);

/* Launch an executable directly (never via a shell).
 * `args` is an optional GPtrArray of UTF-8 char* (excluding argv[0]).
 * Returns 0 on success (sets *out_pid if non-NULL), -1 on failure. */
int ns_plat_launch_process(const char *exe, const GPtrArray *args,
                           unsigned long *out_pid, char **out_err);

#endif /* NS_GUI_PLATFORM_H */
