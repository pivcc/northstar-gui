/* Shadow header: replaces the official <web-text-lib/pangocairo.h> via the
 * stage tree, so src/ns_pango.h stays byte-for-byte identical to upstream.
 *
 * Why this works: ns_pango.h uses angle includes, which resolve by -I order.
 * build.py copies this file over stage/src/web-text-lib/pangocairo.h. No
 * official source file is edited.
 *
 * The whole text stack is provided by the local DirectWrite/GDI backend.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NS_GUI_SHADOW_PANGOCAIRO_H
#define NS_GUI_SHADOW_PANGOCAIRO_H

#include <text_dwrite/ns_pango_dw.h>

#endif
