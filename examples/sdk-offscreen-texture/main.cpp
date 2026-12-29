/* Northstar GUI Offscreen Texture Consumer Demo (C++17 / zero SDL3).
 *
 * Demonstrates the engine-embedding loop using RAII:
 *   - Render HTML/CSS/JS to a BGRA8888 framebuffer
 *   - Consume incremental damage_rects[] (upload only dirty regions to GPU)
 *   - Evaluate DOM updates and check is_idle()
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "northstar_gui_headless.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace {

struct HeadlessDeleter {
    void operator()(NsGuiHeadless *hl) const noexcept {
        if (hl) ns_gui_headless_free(hl);
    }
};
using HeadlessPtr = std::unique_ptr<NsGuiHeadless, HeadlessDeleter>;

constexpr const char *kHudHtml =
    "<!doctype html><meta charset='utf-8'><title>HUD Overlay (C++17)</title>"
    "<style>"
    "*{box-sizing:border-box;}"
    "body{margin:0;padding:24px;background:#0b1120;color:#e2e8f0;font-family:\"Microsoft YaHei\",\"Noto Sans CJK SC\",sans-serif;}"
    ".hud{display:inline-block;padding:12px 20px;border:1px solid #334155;border-radius:10px;background:#1e293b;}"
    "#val{font-weight:700;color:#38bdf8;font-size:20px;}"
    "</style>"
    "<div class='hud'>Score: <span id='val'>0</span></div>";

std::uint64_t
hash_frame(const NsGuiHeadlessFrame &fr) noexcept
{
    std::uint64_t h = 1469598103934665603ULL;
    for (int y = 0; y < fr.height; y += 8) {
        const std::uint8_t *row = fr.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(fr.stride);
        for (int x = 0; x < fr.width * 4; x += 16)
            h = (h ^ row[x]) * 1099511628211ULL;
    }
    return h;
}

} // namespace

int
main()
{
    HeadlessPtr hl(ns_gui_headless_create(640, 240, 1.0));
    if (!hl)
        return 1;

    ns_gui_headless_set_html(hl.get(), kHudHtml);
    NsGuiHeadlessFrame fr{};
    if (ns_gui_headless_render(hl.get(), &fr, 5000) != 1) {
        std::fprintf(stderr, "initial render failed\n");
        return 2;
    }
    std::printf("[tex-cpp] frame gen=%llu size=%dx%d full=%d n_damage=%d hash=%016llx\n",
                static_cast<unsigned long long>(fr.generation), fr.width, fr.height,
                fr.full_damage, fr.n_damage, static_cast<unsigned long long>(hash_frame(fr)));

    for (int step = 1; step <= 3; ++step) {
        const std::string js =
            "document.getElementById('val').textContent='" + std::to_string(step * 100) + "';";
        ns_gui_headless_eval(hl.get(), js.c_str());
        if (ns_gui_headless_render(hl.get(), &fr, 2000) == 1) {
            std::printf("[tex-cpp] frame gen=%llu full=%d n_damage=%d",
                        static_cast<unsigned long long>(fr.generation), fr.full_damage, fr.n_damage);
            for (int i = 0; i < fr.n_damage; ++i) {
                std::printf(" [%d,%d %dx%d]",
                            fr.damage_rects[i].x, fr.damage_rects[i].y,
                            fr.damage_rects[i].w, fr.damage_rects[i].h);
            }
            std::printf(" hash=%016llx idle=%d\n",
                        static_cast<unsigned long long>(hash_frame(fr)),
                        ns_gui_headless_is_idle(hl.get()));
        }
    }
    return 0;
}
