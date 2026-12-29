python = import('python').find_installation()

# Files compiled into the binary, each as a NUL-terminated
# `static const char <symbol>[]` in its own generated header:
# [header, file, symbol].
ns_embeds = [
  ['polyfills.h', files('../data/js/polyfills.js'), 'ns_js_polyfills_src'],
  ['wpt_hook.h', files('../data/js/wpt-hook.js'), 'ns_wpt_hook_src'],
  ['typed_om.h', files('../data/js/typed-om.js'), 'ns_js_typed_om_src'],
]

# The Google Safe Browsing API key, read from NS_SAFE_BROWSING_API_KEY at
# build time into a generated header so it never sits in the tree or on a
# compiler command line. Empty when unset: only the local list is used.
sb_key_h = custom_target(
  'ns_sb_key.h',
  input: '../scripts/gen-safebrowsing-key.py',
  output: 'ns_sb_key.h',
  command: [python, '@INPUT@', '@OUTPUT@'],
  build_always_stale: true,
)

# PDF.js and the viewer script, embedded as C strings for src/pdf.c.
pdf_viewer_embedded = {}
if have_pdfjs
  pdf_viewer_embedded = pdfjs_embedded + {
    'pdf_viewer_js': files('../data/js/pdf-viewer.js'),
    'pdf_viewer_css': files('../data/js/pdf-viewer.css'),
  }
endif
pdf_viewer_headers = []
foreach name, src : pdf_viewer_embedded
  ns_embeds += [[name + '.h', src, 'ns_' + name]]
endforeach
if have_pdfjs
  pdfjs_font_includes = []
  pdfjs_font_rows = []
  foreach font : pdfjs_standard_fonts
    i = pdfjs_font_rows.length()
    ns_embeds += [['pdfjs_font_@0@.h'.format(i), [font],
                   'ns_pdfjs_font_@0@'.format(i)]]
    pdfjs_font_includes += '#include "pdfjs_font_@0@.h"'.format(i)
    pdfjs_font_rows += ('    { "@0@", (const unsigned char *)ns_pdfjs_font_@1@,' +
                        ' sizeof ns_pdfjs_font_@1@ - 1 },').format(
      fs.name(font), i)
  endforeach
endif

subdir('embedded')
ns_embedded_inc = include_directories('embedded')

# SQLite-backed state. Pulled out of the main list so the offline build can
# swap the lot for no_sqlite_stubs.c and drop libsqlite3 entirely.
northstar_storage_sources = files(
  'cache.c',
  'history.c',
  'idb.c',
  'sqlite_db.c',
)

# Sources that need a transport (WebSocket, SSE) or OpenSSL (WebCrypto, the
# safe-browsing hashes). The offline build drops them and links the stub
# translation units instead, which keep their entry points resolvable.
northstar_optional_sources = files(
  'eventsource.c',
  'js_webcrypto.c',
  'safebrowsing.c',
  'safebrowsing_google.c',
  'webcrypto.c',
  'ws.c',
)

northstar_engine_sources = files(
  'anim.c',
  'bytecode_cache.c',
  'bookmarks.c',
  'config.c',
  'csp.c',
  'css.c',
  'css_calc.c',
  'css_media.c',
  'css_prop_syntax.c',
  'css_syntax.c',
  'datetime.c',
  'debuglog.c',
  'damage.c',
  'dom.c',
  'download_name.c',
  'encoding.c',
  'engine.c',
  'mainctx.c',
  'ext.c',
  'fetch_policy.c',
  'forms.c',
  'camera.c',
  'font.c',
  'html.c',
  'i18n.c',
  'image.c',
  'smil.c',
  'svg.c',
  'video.c',
  'av1.c',
  'mse.c',
  'progressive.c',
  'mp4.c',
  'webm.c',
  'yuv.c',
  'vp9.c',
  'avc.c',
  'h264.c',
  'videodec.c',
  'gstvideo.c',
  'mfvideo.c',
  'videoworker.c',
  'videolayer.c',
  'audiodec.c',
  'audio/mp3.c',
  'audio/aac.c',
  'js_mse.c',
  'image_ico.c',
  'image_wuffs.c',
  'js.c',
  'js_canvas.c',
  'js_intl.c',
  'js_date.c',
  'js_encoding.c',
  'js_media.c',
  'js_perf.c',
  'js_realm.c',
  'js_receiver.c',
  'quickjs_compat.c',
  'layout.c',
  'mathml.c',
  'media_types.c',
  'net.c',
  'netutil.c',
  'content_decode.c',
  'paint.c',
  'pdf.c',
  'print.c',
  'render.c',
  'security.c',
  'shared_buffer.c',
  'selection.c',
  'spellcheck.c',
  'texture.c',
  'trace.c',
  'wasm.c',
  'webaudio.c',
  'html_lexbor.c',
  'xml.c',
)

if offline
  northstar_engine_sources += files(
    'offline_stubs.c',
    'no_sqlite_stubs.c',
    'offline_net_shim.c',
  )
  # Only Windows static dwrite builds omit libgio and use gio_shim.c (which
  # emits PE __imp_* slots); Linux/macOS link system gio-2.0 directly.
  if host_system == 'windows' and use_dwrite
    northstar_engine_sources += files('gio_shim.c')
  endif
else
  northstar_engine_sources += northstar_optional_sources
  northstar_engine_sources += northstar_storage_sources
endif

# GTK-free helpers used by the desktop executable but not the engine UI:
# the headless render driver. Kept in src/ as common code; the GTK frontend
# itself lives in src/gtk/.
northstar_app_sources = files(
  'headless.c',
)

if have_avif
  northstar_engine_sources += files('image_avif.c')
endif

# Always compiled: without NS_ENABLE_WEBGL they reduce to stubs.
northstar_engine_sources += files('webgl.c', 'glctx.c', 'glsl_validate.c')

northstar_win_resources = []
if host_system == 'windows'
  windows = import('windows')
  northstar_win_resources = windows.compile_resources(
    'northstar.rc',
    depend_files: files('../data/icons/northstar.ico'),
  )
endif

northstar_deps = [
  glib,
  gobject,
  cairo,
  pango,
  pangocairo,
  libpangoft2,
  libm,
  libquickjs,
  libwuffs,
  libplmpeg,
  liblexbor,
  libwamr,
  zlib,
  webgl_deps,
]

if not offline
  northstar_deps += [
    gio,
    libcurl,
    libcrypto,
    libpsl,
    sqlite3,
    libbrotlidec,
    libzstd,
  ]
else
  if not (host_system == 'windows' and use_dwrite)
    northstar_deps += [gio]
  endif
  # Offline builds provide stubs in offline_net_shim.c, so only headers
  # (never link flags) are needed when installed outside default include
  # paths (e.g. Homebrew on macOS).
  foreach hdr_dep : [libcurl, libcrypto, libpsl, sqlite3]
    if hdr_dep.found()
      northstar_deps += [hdr_dep.partial_dependency(compile_args: true, includes: true)]
    endif
  endforeach
endif
if have_seccomp
  northstar_deps += [libseccomp]
endif
if have_av1
  northstar_deps += [libdav1d]
endif
if have_vp9
  northstar_deps += [libvpx]
endif
if have_h264
  northstar_deps += [libopenh264]
endif
if have_opus
  northstar_deps += [libopus]
endif
if have_avif
  northstar_deps += [libavif]
endif
if have_enchant
  northstar_deps += [libenchant]
endif
if have_fontconfig
  northstar_deps += [libfontconfig]
endif
if have_freetype
  northstar_deps += [libfreetype]
endif
if have_gstreamer
  northstar_deps += [libgstreamer, libgstapp, libgstvideo]
endif
if have_media_foundation
  northstar_deps += [libmfuuid, libole32]
endif

northstar_win_subsystem = host_system == 'windows' ? 'windows' : 'console'

northstar_link_args = []
if host_system == 'windows'
  northstar_link_args += cc.get_supported_link_arguments(
    ['-Wl,--stack,8388608'],
  )
  northstar_deps += [
    cc.find_library('bcrypt'),
    cc.find_library('advapi32'),
    cc.find_library('shell32'),
    cc.find_library('user32'),
  ]
elif host_system == 'linux'
  northstar_link_args += cc.get_supported_link_arguments(
    ['-Wl,-z,stack-size=2097152'],
  )
elif host_system == 'netbsd'
  northstar_link_args += cc.get_supported_link_arguments(
    ['-Wl,--allow-shlib-undefined'],
  )
endif

if host_system == 'windows'
  executable(
    'northstar-launcher',
    files('win_launcher.c') + northstar_win_resources,
    pie: false,
    win_subsystem: 'windows',
    dependencies: [cc.find_library('user32'), cc.find_library('shell32')],
  )
endif

northstar_audio_sources = files('audio/stub.c')
northstar_audio_deps = []
if sdl3_dep.found()
  northstar_audio_sources = files('audio/audio.c')
  northstar_audio_deps = [sdl3_dep, libplmpeg, libvorbisfile, libopusfile,
                          libm]
else
  message('SDL3 not found — in-process audio playback disabled')
endif

if gtk4.found()
  subdir('gtk')
endif

# Lite shell (SDL3 window + software surface), from the local fork.
subdir('lite')
