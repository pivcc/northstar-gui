project(
  'northstar',
  'c',
  version: '1.0.35-dev',
  license: 'GPL-3.0-or-later',
  license_files: ['LICENSE', 'THIRD-PARTY-LICENSES.md'],
  default_options: {
    'c_std': 'gnu2x,c2x,gnu11,c11',
    'warning_level': '2',
    'buildtype': 'release',
    'optimization': '3',
    'b_lto': true,
    'b_ndebug': 'true',
    'b_pie': true,
  },
  meson_version: '>=1.3',
)

cc = meson.get_compiler('c')
fs = import('fs')
host_system = host_machine.system()

# Offline configuration: no transport at all. Only file:, data: and about:
# URLs are served, so libcurl, OpenSSL, GIO, SQLite and the WebSocket/SSE
# clients are left out of the build entirely (see src/meson.build stubs).
offline = get_option('offline')
if offline
  add_project_arguments('-DNS_OFFLINE=1', language: 'c')
  if host_system == 'windows'
    # curl.h marks every declaration __declspec(dllimport) without this, which
    # would demand the __imp_curl_* import thunks even though no DLL is linked.
    add_project_arguments('-DCURL_STATICLIB=1', language: 'c')
  endif
  message('Offline build: no network stack; only file:, data: and about: URLs.')
endif

common_warning_flags = [
  '-Wshadow',
  '-Wpointer-arith',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wmissing-declarations',
  '-Wold-style-definition',
  '-Wcast-align',
  '-Wwrite-strings',
  '-Wformat=2',
  '-Wformat-security',
  '-Wnull-dereference',
  '-Wlogical-op',
  '-Wundef',
  '-Wvla',
  '-Winit-self',
  '-Wredundant-decls',
]

suppressed_warnings = [
  '-Wno-constant-logical-operand',
]

# A C library without level 3 (glibc before 2.34) treats it as level 2.
hardening_c_flags = [
  '-fstack-protector-strong',
  '-fstack-clash-protection',
  '-fcf-protection=full',
  '-U_FORTIFY_SOURCE',
  '-D_FORTIFY_SOURCE=3',
]

hardening_link_flags = [
  '-Wl,-z,relro',
  '-Wl,-z,now',
  '-Wl,-z,noexecstack',
  '-Wl,-z,separate-code',
]

add_project_arguments(
  cc.get_supported_arguments(common_warning_flags + suppressed_warnings +
                             hardening_c_flags),
  language: 'c',
)

add_project_link_arguments(
  cc.get_supported_link_arguments(hardening_link_flags),
  language: 'c',
)

ns_buildtype = get_option('buildtype')
ns_is_release = (ns_buildtype == 'release' or ns_buildtype == 'minsize')
add_project_arguments(
  cc.get_supported_arguments(['-ffunction-sections', '-fdata-sections']),
  language: 'c',
)
add_project_arguments(
  cc.get_supported_arguments(['-fno-strict-aliasing']),
  language: 'c',
)
add_project_link_arguments(
  cc.get_supported_link_arguments(['-fno-strict-aliasing']),
  language: 'c',
)
add_project_link_arguments(
  cc.get_supported_link_arguments(['-Wl,--gc-sections']),
  language: 'c',
)
if ns_is_release
  add_project_link_arguments(
    cc.get_supported_link_arguments(['-Wl,-s']),
    language: 'c',
  )
else
  add_project_arguments(
    cc.get_supported_arguments(['-g3', '-fno-omit-frame-pointer']),
    language: 'c',
  )
endif
if get_option('b_lto') and cc.get_id() == 'clang' and host_system == 'windows'
  llvm_ar = find_program('llvm-ar-' + cc.version().split('.')[0], 'llvm-ar',
                         required: false)
  if not llvm_ar.found()
    error('LTO with clang needs llvm-ar; install it (MSYS2: pacman -S ' +
          'mingw-w64-ucrt-x86_64-llvm-tools) or configure with -Db_lto=false')
  endif
endif

if get_option('b_lto') and cc.get_id() == 'gcc'
  add_project_link_arguments(
    cc.get_supported_link_arguments(['-flto=auto']),
    language: 'c',
  )
endif

ns_release_profile = get_option('b_lto') ? 'release (LTO + stripped + hardened)' : 'release (stripped + hardened)'
message('northstar build profile: ' +
        (ns_is_release ? ns_release_profile
                       : 'development (debug symbols + frame pointer + hardened)'))

text_backend = get_option('text_backend')
use_dwrite = text_backend == 'dwrite'

ns_floors = {
  'glib-2.0': '>=2.80',
  'gobject-2.0': '>=2.80',
  'cairo': '>=1.18',
}
linux_semi_static = host_system == 'linux' and get_option('linux_semi_static')
if linux_semi_static
  # Override non-universal desktop deps before the floor checks and subdir('src')
  # so upstream web-text-lib picks up static fribidi/libthai without patching upstream/.
  meson.override_dependency('fribidi', dependency('fribidi', static: true, required: true))
  thai_static_dep = dependency('libthai', static: true, required: false)
  if thai_static_dep.found()
    meson.override_dependency('libthai', thai_static_dep)
  endif
endif

if not (offline and host_system == 'windows' and use_dwrite)
  ns_floors += {
    'gio-2.0': '>=2.80',
    'harfbuzz': '>=8.3',
    'fribidi': '>=1.0.6',
    'fontconfig': '>=2.15',
  }
  if not offline
    ns_floors += {
      'gtk4': host_system == 'windows' ? '>=4.22.1' : '>=4.14',
      'libcurl': '>=8.5',
    }
  endif
endif
ns_unmet_floors = []
foreach name, floor : ns_floors
  if not dependency(name, version: floor, required: false).found()
    installed = dependency(name, required: false)
    ns_unmet_floors += '  @0@ @1@ (@2@)'.format(name, floor,
      installed.found() ? 'found ' + installed.version() : 'not found')
  endif
endforeach
if ns_unmet_floors.length() > 0
  error('Northstar Web Browser needs newer system libraries than this machine has:\n' +
        '\n'.join(ns_unmet_floors) + '\n' +
        'Ubuntu 24.04, Debian 13 and Fedora 40 are the oldest releases of ' +
        'their distributions that ship all of them; see docs/en/building.md.')
endif

# dwrite build (Windows): static GLib family (MSYS2 ships the .a archives).
ns_static_glib = (host_system == 'windows' and use_dwrite)
if ns_static_glib
  add_project_arguments(
    '-DGLIB_STATIC_COMPILATION=1',
    '-DGOBJECT_STATIC_COMPILATION=1',
    '-DGIO_STATIC_COMPILATION=1',
    '-DCAIRO_WIN32_STATIC_BUILD=1',
    language: 'c',
  )
endif

glib    = dependency('glib-2.0', version: ns_floors['glib-2.0'], static: ns_static_glib)
gobject = dependency('gobject-2.0', version: ns_floors['gobject-2.0'], static: ns_static_glib)
gio     = dependency('gio-2.0', version: '>=2.80', required: not (offline and host_system == 'windows'))
cairo   = dependency('cairo', version: ns_floors['cairo'], static: ns_static_glib)

gtk4 = dependency('gtk4', version: host_system == 'windows' ? '>=4.22.1' : '>=4.14',
                  required: not offline)
if gtk4.found()
  if host_system == 'windows'
    message('GTK @0@ — Windows requires the MSYS2 stock GTK (>= 4.22.1).'.format(gtk4.version()))
  elif gtk4.version().version_compare('>=4.22')
    message('GTK @0@ — preferred (>= 4.22).'.format(gtk4.version()))
  else
    warning('GTK @0@ meets the 4.14 minimum, but Northstar Web Browser prefers >= 4.22 for the newer GSK renderers.'.format(gtk4.version()))
  endif
endif

if offline
  libcurl      = dependency('libcurl', version: '>=8.5', required: false)
  libcrypto    = dependency('libcrypto', required: false)
  libpsl       = dependency('libpsl', required: false)
  sqlite3      = dependency('sqlite3', required: false)
  libbrotlidec = dependency('libbrotlidec', required: false)
  libzstd      = dependency('libzstd', required: false)
else
  libcurl = dependency('libcurl', version: ns_floors['libcurl'])
  if libcurl.version().version_compare('<8.11')
    warning('libcurl @0@ predates stable WebSocket support (curl 8.11): WebSocket will be unavailable at runtime unless this libcurl was built with the ws/wss protocols.'.format(libcurl.version()))
  endif
  libcrypto    = dependency('libcrypto')
  libpsl       = dependency('libpsl')
  sqlite3      = dependency('sqlite3')
  libbrotlidec = dependency('libbrotlidec', required: false)
  libzstd      = dependency('libzstd', required: false)
endif
libm = cc.find_library('m', required: false)

if use_dwrite
  libfontconfig = disabler()
  have_fontconfig = false
  libfreetype = disabler()
  have_freetype = false
  add_project_arguments('-DNS_TEXT_DWRITE=1', language: 'c')
else
  libfontconfig = dependency('fontconfig', version: ns_floors['fontconfig'],
                             required: false)
  have_fontconfig = libfontconfig.found()
  libfreetype = dependency('freetype2', required: false)
  have_freetype = libfreetype.found()
endif

libdav1d = dependency('dav1d', version: '>= 1.0.0', required: get_option('av1'))
have_av1 = libdav1d.found()
libvpx = dependency('vpx', version: '>= 1.8.0', required: get_option('vp9'))
have_vp9 = libvpx.found()
libopenh264 = dependency('openh264', version: '>= 2.0.0', required: get_option('h264'))
have_h264 = libopenh264.found()
gst_wanted = get_option('gstreamer').disable_auto_if(host_system != 'linux')
libgstreamer = dependency('gstreamer-1.0', version: '>= 1.18', required: gst_wanted)
libgstapp = dependency('gstreamer-app-1.0', version: '>= 1.18', required: gst_wanted)
libgstvideo = dependency('gstreamer-video-1.0', version: '>= 1.18', required: gst_wanted)
have_gstreamer = libgstreamer.found() and libgstapp.found() and libgstvideo.found()
have_media_foundation = false
if host_system == 'windows'
  mf_wanted = get_option('mediafoundation')
  libmfuuid = cc.find_library('mfuuid', required: mf_wanted)
  libole32 = cc.find_library('ole32', required: mf_wanted)
  have_media_foundation = libmfuuid.found() and libole32.found() and \
                          cc.has_header('mftransform.h', required: mf_wanted)
endif
libopus = dependency('opus', required: false)
have_opus = libopus.found() and not offline
libavif = dependency('libavif', required: get_option('avif'))
have_avif = libavif.found()

webgl_feature = get_option('webgl')
have_webgl = false
webgl_deps = []
if webgl_feature.allowed()
  epoxy = dependency('epoxy', required: webgl_feature)
  have_egl = epoxy.found() and cc.has_header('epoxy/egl.h', dependencies: epoxy)
  have_gl_backend = host_system in ['darwin', 'windows'] or have_egl
  glslang_pc = dependency('glslang', method: 'pkg-config', required: false)
  glslang_lib_dirs = []
  glslang_cflags = []
  if glslang_pc.found()
    glslang_libdir = glslang_pc.get_variable(pkgconfig: 'libdir', default_value: '')
    glslang_incdir = glslang_pc.get_variable(pkgconfig: 'includedir', default_value: '')
    if glslang_libdir != ''
      glslang_lib_dirs = [glslang_libdir]
    endif
    if glslang_incdir != ''
      glslang_cflags = ['-I' + glslang_incdir]
    endif
  else
    glslang_prefixes = {
      'darwin': ['/opt/homebrew', '/usr/local'],
      'freebsd': ['/usr/local'],
      'dragonfly': ['/usr/local'],
      'openbsd': ['/usr/local'],
      'netbsd': ['/usr/pkg'],
    }.get(host_system, [])
    foreach glslang_prefix : glslang_prefixes
      glslang_lib_dirs += glslang_prefix / 'lib'
      glslang_cflags += '-I' + glslang_prefix / 'include'
    endforeach
  endif
  glslang_lib = cc.find_library('glslang', dirs: glslang_lib_dirs,
                                required: false)
  glslang_limits = cc.find_library('glslang-default-resource-limits',
                                   dirs: glslang_lib_dirs, required: false)
  have_glslang = glslang_lib.found() and glslang_limits.found() and \
                 cc.has_header('glslang/Include/glslang_c_interface.h',
                               args: glslang_cflags) and \
                 cc.has_header('glslang/Public/resource_limits_c.h',
                               args: glslang_cflags)
  have_webgl = epoxy.found() and have_gl_backend and have_glslang
  if have_webgl
    webgl_deps = [epoxy, declare_dependency(compile_args: glslang_cflags),
                  glslang_lib, glslang_limits]
    if host_system != 'windows'
      webgl_deps += dependency('threads')
    endif
    cxx_runtime_name = host_system == 'darwin' ? 'c++' : 'stdc++'
    cxx_runtime = cc.find_library(cxx_runtime_name, required: false)
    if cxx_runtime.found()
      webgl_deps += cxx_runtime
    elif host_system != 'darwin' and cc.has_link_argument('-l:libstdc++.so.6')
      webgl_deps += declare_dependency(link_args: ['-l:libstdc++.so.6'])
    endif
    if host_system == 'darwin'
      webgl_deps += dependency('appleframeworks', modules: ['OpenGL'])
    endif
  elif webgl_feature.enabled()
    error('-Dwebgl=enabled needs libepoxy and glslang')
  else
    warning('libepoxy or the glslang shader validator was not found: building WITHOUT WebGL.')
  endif
endif

pdfjs_embedded = {}
pdfjs_standard_fonts = []
pdfjs_source = 'not built'
if not get_option('pdfjs').disabled()
  if get_option('pdfjs_dir') != ''
    pdfjs_root = get_option('pdfjs_dir')
    if not fs.is_dir(pdfjs_root)
      error('-Dpdfjs_dir: @0@ is not a directory'.format(pdfjs_root))
    endif
    pdfjs_candidates = {
      'pdfjs_lib': ['build/pdf.min.mjs', 'build/pdf.mjs'],
      'pdfjs_worker': ['build/pdf.worker.min.mjs', 'build/pdf.worker.mjs'],
      'pdfjs_openjpeg': ['wasm/openjpeg.wasm', 'web/wasm/openjpeg.wasm'],
      'pdfjs_jbig2': ['wasm/jbig2.wasm', 'web/wasm/jbig2.wasm'],
      'pdfjs_qcms': ['wasm/qcms_bg.wasm', 'web/wasm/qcms_bg.wasm'],
    }
    foreach name, rels : pdfjs_candidates
      pdfjs_found = ''
      foreach rel : rels
        if pdfjs_found == '' and fs.is_file(pdfjs_root / rel)
          pdfjs_found = pdfjs_root / rel
        endif
      endforeach
      if pdfjs_found == ''
        error('-Dpdfjs_dir: @0@ has none of @1@'.format(pdfjs_root, ', '.join(rels)))
      endif
      pdfjs_embedded += {name: files(pdfjs_found)}
    endforeach
    pdfjs_font_dir = ''
    foreach rel : ['standard_fonts', 'web/standard_fonts']
      if pdfjs_font_dir == '' and fs.is_dir(pdfjs_root / rel)
        pdfjs_font_dir = pdfjs_root / rel
      endif
    endforeach
    if pdfjs_font_dir == ''
      error('-Dpdfjs_dir: @0@ has neither standard_fonts nor web/standard_fonts'.format(pdfjs_root))
    endif
    foreach name : ['FoxitDingbats.pfb', 'FoxitFixed.pfb', 'FoxitFixedBold.pfb',
                    'FoxitFixedBoldItalic.pfb', 'FoxitFixedItalic.pfb',
                    'FoxitSerif.pfb', 'FoxitSerifBold.pfb',
                    'FoxitSerifBoldItalic.pfb', 'FoxitSerifItalic.pfb',
                    'FoxitSymbol.pfb']
      if not fs.is_file(pdfjs_font_dir / name)
        error('-Dpdfjs_dir: @0@ lacks the standard font @1@'.format(pdfjs_font_dir, name))
      endif
      pdfjs_standard_fonts += files(pdfjs_font_dir / name)
    endforeach
    pdfjs_source = 'custom from ' + pdfjs_root
  else
    pdfjs_sub = subproject('pdfjs-dist', required: get_option('pdfjs'))
    if pdfjs_sub.found()
      pdfjs_embedded = pdfjs_sub.get_variable('pdfjs_embedded')
      pdfjs_standard_fonts = pdfjs_sub.get_variable('pdfjs_standard_fonts', [])
      pdfjs_version = pdfjs_sub.get_variable('pdfjs_version', 'pinned')
      pdfjs_source = pdfjs_version + ' (subprojects/pdfjs-dist.wrap)'
    endif
  endif
endif
have_pdfjs = pdfjs_embedded.keys().length() > 0

sdl3_dep = dependency('sdl3', version: '>=3.2.0', required: get_option('audio'),
                      not_found_message: 'Northstar needs SDL3 3.2 or newer for audio.')
libvorbisfile = dependency('vorbisfile', required: false)
libopusfile = dependency('opusfile', required: false)
libenchant = dependency('enchant-2', required: false)
have_enchant = libenchant.found() and not offline

libseccomp = dependency('libseccomp', required: host_system == 'linux', static: linux_semi_static)
have_seccomp = libseccomp.found()

libwuffs = dependency('wuffs', fallback: ['wuffs', 'wuffs_dep'])
libplmpeg = dependency('plmpeg', fallback: ['plmpeg', 'plmpeg_dep'])
zlib = dependency('zlib')

if use_dwrite
  # Always use the static subproject lexbor so no shared lexbor DLL is imported.
  liblexbor = subproject('lexbor').get_variable('lexbor_dep')
else
  liblexbor = dependency('lexbor', version: '>=3.0.0',
                         fallback: ['lexbor', 'lexbor_dep'])
endif

ns_feature_macros = {
  'NS_HAVE_FONTCONFIG=1': have_fontconfig,
  'NS_HAVE_FREETYPE=1': have_freetype,
  'NS_HAVE_AV1': have_av1,
  'NS_HAVE_VP9': have_vp9,
  'NS_HAVE_H264': have_h264,
  'NS_HAVE_GSTREAMER': have_gstreamer,
  'NS_HAVE_MEDIA_FOUNDATION': have_media_foundation,
  'NS_HAVE_OPUS': have_opus,
  'NS_HAVE_AVIF=1': have_avif,
  'NS_ENABLE_WEBGL=1': have_webgl,
  'NS_HAVE_CGL=1': have_webgl and host_system == 'darwin',
  'NS_HAVE_EGL=1': have_webgl and host_system not in ['darwin', 'windows'],
  'NS_HAVE_PDFJS=1': have_pdfjs,
  'NS_HAVE_VORBISFILE=1': libvorbisfile.found() and not offline,
  'NS_HAVE_OPUSFILE=1': libopusfile.found() and not offline,
  'NS_AUDIO_PLAYBACK=1': sdl3_dep.found(),
  'NS_AUDIO_NATIVE_VORBIS=1': sdl3_dep.found() and libvorbisfile.found(),
  'NS_AUDIO_NATIVE_OPUS=1': sdl3_dep.found() and libopusfile.found(),
  'NS_HAVE_ENCHANT=1': have_enchant,
  'NS_HAVE_SECCOMP=1': have_seccomp,
  'NS_HAVE_BROTLI_DEC=1': libbrotlidec.found() and not offline,
  'NS_HAVE_ZSTD=1': libzstd.found() and not offline,
}
foreach macro, enabled : ns_feature_macros
  if enabled
    add_project_arguments('-D' + macro, language: 'c')
  endif
endforeach
add_project_arguments('-DNS_LEXBOR_VERSION="' + liblexbor.version() + '"',
                      language: 'c')

build_date = get_option('build_date')
if build_date == ''
  date_cmd = run_command('date', '-u', '+%Y-%m-%d', check: false)
  if date_cmd.returncode() == 0
    build_date = date_cmd.stdout().strip()
  endif
endif
add_project_arguments('-DNS_BUILD_DATE="' + build_date + '"', language: 'c')
add_project_arguments('-DNS_VERSION="' + meson.project_version() + '"', language: 'c')

libquickjs = subproject('quickjs').get_variable('quickjs_dep')
add_project_arguments('-DNS_QUICKJS_VERSION="' + libquickjs.version() + '"',
                      language: 'c')

wasm_feature = get_option('wasm').require(
  host_machine.cpu_family() == 'x86_64' or
    (host_machine.cpu_family() == 'aarch64' and host_system != 'windows'),
  error_message: 'wasm (WAMR) is built only for x86-64 and 64-bit Arm ' +
                 '(not Arm Windows); build with -Dwasm=disabled')
have_wasm = wasm_feature.allowed()
if have_wasm
  wamr_parent_c_args = cc.get_supported_arguments(
    hardening_c_flags + ['-ffunction-sections', '-fdata-sections'])
  if not ns_is_release
    wamr_parent_c_args += cc.get_supported_arguments(
      ['-g3', '-fno-omit-frame-pointer'])
  endif
  libwamr = subproject('wamr',
    default_options: {'parent_c_args': wamr_parent_c_args},
  ).get_variable('libwamr')
else
  libwamr = declare_dependency()
endif

install_subdir(
  'data/icons/hicolor/scalable/apps',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable',
  exclude_files: ['northstar.gif'],
)

install_data(
  'data/icons/hicolor/scalable/apps/northstar.gif',
  install_dir: get_option('datadir') / 'northstar',
)

install_data(
  'LICENSE',
  'THIRD-PARTY-LICENSES.md',
  install_dir: get_option('datadir') / 'northstar',
)

install_data(
  'data/safebrowsing.list',
  install_dir: get_option('datadir') / 'northstar',
)

install_subdir(
  'data/i18n',
  install_dir: get_option('datadir') / 'northstar',
)

install_data(
  'data/northstar.desktop',
  install_dir: get_option('datadir') / 'applications',
  rename: 'org.northstar.WebBrowser.desktop',
)

install_data(
  'data/org.northstar.WebBrowser.metainfo.xml',
  install_dir: get_option('datadir') / 'metainfo',
)

summary({
  'WebAssembly (WAMR)': have_wasm,
  'PDF viewer (PDF.js)': pdfjs_source,
  'AV1 video (dav1d)': have_av1,
  'VP9 video (libvpx)': have_vp9,
  'H.264 video (OpenH264)': have_h264,
  'Video via GStreamer': have_gstreamer,
  'Video via Media Foundation': have_media_foundation,
  'Opus in WebM (libopus)': have_opus,
  'AVIF images (libavif)': have_avif,
  'WebGL 1 / 2 (libepoxy, glslang)': have_webgl,
  'Audio playback (SDL3)': sdl3_dep.found(),
  'JavaScript engine': 'QuickJS ' + libquickjs.version(),
  'Offline shell': offline,
  'Text backend': text_backend,
}, section: 'Features')

if use_dwrite
  text_dw_inc = include_directories('src')
  text_dw_lib = static_library('ns-text-dwrite',
    files(
      'src/text_dwrite/ns_pango_dwrite.c',
      'src/text_dwrite/ns_text_backend_dwrite.c',
    ),
    dependencies: [glib, cairo, cc.find_library('gdi32'), cc.find_library('ole32')],
    include_directories: text_dw_inc,
    c_args: ['-DNS_TEXT_DWRITE=1'],
    override_options: ['c_std=gnu11', 'warning_level=0'],
  )
  pango       = declare_dependency(link_with: text_dw_lib, include_directories: text_dw_inc)
  pangocairo  = declare_dependency(link_with: text_dw_lib, include_directories: text_dw_inc)
  libpangoft2 = declare_dependency()
else
  subdir('src/web-text-lib')
  pango       = web_text_dep
  pangocairo  = web_text_cairo_dep
  libpangoft2 = web_text_fc_dep
endif

subdir('src')
