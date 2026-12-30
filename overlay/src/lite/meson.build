# Northstar GUI: the GTK-free shell (minimal SDL3 window + software surface).
# Links no GTK/GDK/GSK at all — only the engine plus GLib/Cairo/SDL3.

northstar_gui_core_sources = files(
  'lite_app.c',
  'lite_view.c',
  'lite_host.c',
  'enginethread.c',
  '../page_session.c',
  '../libnorthstar.c',
  '../threaddump.c',
)

if host_machine.system() == 'windows'
  northstar_gui_core_sources += files('platform/platform_win32.c')
else
  northstar_gui_core_sources += files('platform/platform_posix.c')
endif

northstar_gui_intl_stub = []
if host_machine.system() == 'windows' and get_option('text_backend') == 'dwrite'
  # Static GLib makes pkg-config emit -lintl. GNU libintl.a then pulls in
  # libiconv (1.19 MB) for a message catalogue this build does not ship.
  northstar_gui_intl_stub = files('../../deps-lite/src/libintl_stub.c')
endif

northstar_gui_c_args = [
  '-DNS_GUI=1',
  '-DSDL_MAIN_HANDLED=1',
]
if get_option('http_backend') == 'none'
  northstar_gui_c_args += ['-DNS_GUI_HTTP_BACKEND_NONE=1']
endif
northstar_gui_deps = []
northstar_gui_link_args = []

ns_sdl3_inc_opt = get_option('sdl3_incdir')
ns_sdl3_lib_opt = get_option('sdl3_lib')

if host_machine.system() == 'windows'
  ns_sdl3_incdir = ns_sdl3_inc_opt != '' ? ns_sdl3_inc_opt : join_paths(
    meson.project_source_root(), '..', 'deps', 'sdl3-x64', 'include')
  ns_sdl3_a = ns_sdl3_lib_opt != '' ? ns_sdl3_lib_opt : join_paths(
    meson.project_source_root(), '..', 'deps', 'sdl3-x64', 'lib', 'libSDL3.a')
  northstar_gui_c_args += ['-I' + ns_sdl3_incdir]
  northstar_gui_link_args += [
    ns_sdl3_a,
    '-lgdi32', '-lwinmm', '-lshell32', '-lole32', '-loleaut32', '-limm32', '-lversion', '-lsetupapi',
  ]
  if host_machine.cpu_family() == 'aarch64'
    northstar_gui_link_args += ['-Wl,-Bstatic', '-lwinpthread', '-lc++', '-Wl,-Bdynamic']
  else
    northstar_gui_link_args += [
      '-static-libgcc',
      '-Wl,-Bstatic', '-lwinpthread', '-lstdc++', '-Wl,-Bdynamic',
    ]
  endif
else
  if ns_sdl3_lib_opt != ''
    if ns_sdl3_inc_opt != ''
      northstar_gui_c_args += ['-I' + ns_sdl3_inc_opt]
    endif
    northstar_gui_link_args += [ns_sdl3_lib_opt]
  else
    # Reuse audio's sdl3_dep when found, otherwise require system SDL3 >= 3.2.
    ns_gui_sdl3 = sdl3_dep.found() ? sdl3_dep : dependency('sdl3', version: '>=3.2.0')
    northstar_gui_deps += [ns_gui_sdl3]
  endif
  northstar_gui_deps += [dependency('threads')]
  if host_machine.system() == 'linux'
    northstar_gui_link_args += ['-ldl', '-Wl,--gc-sections', '-Wl,-s']
  endif
endif

if host_machine.system() == 'windows' and get_option('text_backend') == 'dwrite'
  # Satisfy the whole cairo chain from static archives.
  ns_ucrt_libdir = get_option('ucrt_libdir')
  ns_extra_libdir = get_option('extra_libdir')
  ns_gfx_libdir = ns_extra_libdir != '' ? ns_extra_libdir : ns_ucrt_libdir
  ns_cairo_opt = get_option('cairo_lib')
  ns_cairo_a = ns_cairo_opt != '' ? ns_cairo_opt : join_paths(
    meson.project_source_root(), '..', 'deps',
    'cairo-1.18.0', 'build-nofont', 'src', 'libcairo.a')
  northstar_gui_link_args += [
    ns_cairo_a,
    join_paths(ns_gfx_libdir, 'libpixman-1.a'),
    join_paths(ns_gfx_libdir, 'libpng16.a'),
    join_paths(ns_ucrt_libdir, 'libz.a'),
    '-lm', '-lgdi32', '-lmsimg32',
  ]
endif

# Reusable static headless library (engine + lite_view + lite_headless, ZERO SDL3).
northstar_gui_headless_sources = files(
  'lite_headless.c',
  'lite_view.c',
  'enginethread.c',
  '../page_session.c',
  '../libnorthstar.c',
  '../threaddump.c',
)
if host_machine.system() == 'windows'
  northstar_gui_headless_sources += files('platform/platform_win32.c')
else
  northstar_gui_headless_sources += files('platform/platform_posix.c')
endif

northstar_gui_headless = static_library(
  'northstar-gui-headless',
  northstar_engine_sources + northstar_gui_headless_sources +
    northstar_audio_sources + ns_embedded_headers + [sb_key_h] +
    pdf_viewer_headers,
  dependencies: northstar_deps + northstar_audio_deps,
  include_directories: [include_directories('..', '.'), ns_embedded_inc],
  c_args: ['-DNS_GUI=1'],
  install: false,
)

# Reusable static core library (engine + lite runtime, without main()) so
# scripts/build.py --export-sdk can bundle a standalone C/C++ SDK archive.
northstar_gui_core = static_library(
  'northstar-gui-core',
  northstar_engine_sources + northstar_gui_core_sources +
    northstar_audio_sources + ns_embedded_headers + [sb_key_h] +
    pdf_viewer_headers,
  dependencies: northstar_deps + northstar_audio_deps + northstar_gui_deps,
  include_directories: [include_directories('..', '.'), ns_embedded_inc],
  c_args: northstar_gui_c_args,
  install: false,
)

executable(
  'northstar-gui',
  files('lite_main.c') + northstar_gui_intl_stub + northstar_win_resources,
  dependencies: northstar_deps + northstar_audio_deps + northstar_gui_deps,
  link_with: [northstar_gui_core],
  include_directories: [include_directories('..', '.'), ns_embedded_inc],
  c_args: northstar_gui_c_args,
  link_args: northstar_link_args + northstar_gui_link_args,
  win_subsystem: northstar_win_subsystem,
  pie: host_machine.system() != 'windows',
  install: false,
)
