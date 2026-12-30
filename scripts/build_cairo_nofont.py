#!/usr/bin/env python3
"""Build minimal fontconfig/FreeType-free static Cairo 1.18.0 for Windows.

Produces:
    --arch=x64: build/deps/cairo-1.18.0/build-nofont/src/libcairo.a
    --arch=x86: build/deps/x86-prefix/{include,lib,lib/pkgconfig}
                (builds pixman-0.44.2 + libpng-1.6.44 + cairo-1.18.0 static
                 because MSYS2 MinGW32 does not ship static pixman/libpng)

Keeps only Image, Win32 surface/font, PDF (used by engine.c), PNG, and zlib
backends so Windows builds stay zero third-party DLL and avoid pulling in
fontconfig / FreeType / HarfBuzz / GLib / X11.

Usage (MSYS2 UCRT64 / MinGW32):
    python scripts/build_cairo_nofont.py
    python scripts/build_cairo_nofont.py --arch=x86
    python scripts/build_cairo_nofont.py --arch=all
"""
import argparse
import hashlib
import os
import platform
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEPS_SRC = ROOT / 'build' / 'deps'
IS_WIN = platform.system() == 'Windows'

DEFAULT_VERSION = '1.18.0'
DEFAULT_SHA256 = '243a0736b978a33dee29f9cca7521733b78a65b5418206fef7bd1c3d4cf10b64'
CAIRO_URL_TEMPLATE = 'https://www.cairographics.org/releases/cairo-{ver}.tar.xz'

PIXMAN_VERSION = '0.44.2'
PIXMAN_SHA256 = '6349061ce1a338ab6952b92194d1b0377472244208d47ff25bef86fc71973466'
PIXMAN_URL = f'https://www.cairographics.org/releases/pixman-{PIXMAN_VERSION}.tar.gz'

LIBPNG_VERSION = '1.6.44'
LIBPNG_SHA256 = '0ef5b633d0c65f780c4fced27ff832998e71478c13b45dfb6e94f23a82f64f7c'
LIBPNG_URL = f'https://github.com/pnggroup/libpng/archive/refs/tags/v{LIBPNG_VERSION}.tar.gz'

GLIB_VERSION = '2.82.5'
GLIB_SHA256 = '05c2031f9bdf6b5aba7a06ca84f0b4aced28b19bf1b50c6ab25cc675277cbc3f'
GLIB_URL = f'https://download.gnome.org/sources/glib/2.82/glib-{GLIB_VERSION}.tar.xz'

# Header-only deps for offline builds (offline_net_shim.c stubs all symbols;
# MSYS2 dropped mingw-w64-i686-{libpsl,curl} in late 2026).
LIBPSL_VERSION = '0.21.5'
LIBPSL_SHA256 = '1dcc9ceae8b128f3c0b3f654decd0e1e891afc6ff81098f227ef260449dae208'
LIBPSL_URL = f'https://github.com/rockdaboot/libpsl/releases/download/{LIBPSL_VERSION}/libpsl-{LIBPSL_VERSION}.tar.gz'

CURL_VERSION = '8.12.1'
CURL_SHA256 = '0341f1ed97a26c811abaebd37d62b833956792b7607ea3f15d001613c76de202'
CURL_URL = f'https://github.com/curl/curl/releases/download/curl-{CURL_VERSION.replace(".", "_")}/curl-{CURL_VERSION}.tar.xz'


def detect_c_compiler(tc: Path, arch: str) -> Path:
    if arch == 'arm64':
        names = ['clang.exe', 'aarch64-w64-mingw32-clang.exe', 'gcc.exe']
    elif arch == 'x86':
        names = ['gcc.exe', 'i686-w64-mingw32-gcc.exe']
    else:
        names = ['gcc.exe', 'x86_64-w64-mingw32-gcc.exe', 'clang.exe']
    for n in names:
        p = tc / 'bin' / n
        if p.is_file():
            return p
    return tc / 'bin' / names[0]


def detect_toolchain(arch: str) -> Path:
    cands = []
    if arch == 'x86':
        if os.environ.get('NS_MINGW32'):
            cands.append(Path(os.environ['NS_MINGW32']))
        cands.append(Path(r'C:/msys64/mingw32'))
        for exe in ('i686-w64-mingw32-gcc.exe', 'gcc.exe', 'meson.exe'):
            p = shutil.which(exe)
            if p:
                cands.append(Path(p).resolve().parent.parent)
        p = sys.executable
        if p:
            cands.append(Path(p).resolve().parent.parent)
    elif arch == 'arm64':
        if os.environ.get('NS_CLANGARM64'):
            cands.append(Path(os.environ['NS_CLANGARM64']))
        cands.append(Path(r'C:/msys64/clangarm64'))
        for exe in ('clang.exe', 'meson.exe'):
            p = shutil.which(exe)
            if p:
                cands.append(Path(p).resolve().parent.parent)
        p = sys.executable
        if p:
            cands.append(Path(p).resolve().parent.parent)
    else:
        if os.environ.get('NS_UCRT'):
            cands.append(Path(os.environ['NS_UCRT']))
        cands += [Path(r'C:/msys64/ucrt64'), Path(r'C:/msys64/mingw64')]
        p = shutil.which('gcc.exe') or shutil.which('gcc')
        if p:
            cands.append(Path(p).resolve().parent.parent)
    for c in cands:
        if detect_c_compiler(c, arch).is_file():
            return c
    raise SystemExit('MSYS2 %s toolchain not found (checked %s)' % (arch, ', '.join(str(c) for c in cands)))


def win_env(tc: Path, extra_pkg_config: Path = None) -> dict:
    env = os.environ.copy()
    env['PATH'] = str(tc / 'bin').replace('/', '\\') + ';' + env.get('PATH', '')
    tmp = env.get('TEMP') or r'C:\Windows\Temp'
    if (':' not in tmp) or ('/' in tmp and '\\' not in tmp):
        tmp = r'C:\Windows\Temp'
    env['TEMP'] = env['TMP'] = env['TMPDIR'] = tmp
    env['LC_ALL'] = 'C.UTF-8'
    if extra_pkg_config is not None:
        env['PKG_CONFIG_PATH'] = (
            extra_pkg_config.as_posix() + ';' + (tc / 'lib' / 'pkgconfig').as_posix()
        )
    return env


def _on_rm_error(func, path, _exc_info):
    try:
        os.chmod(path, stat.S_IWRITE)
        func(path)
    except OSError:
        pass


def rmtree(p: Path):
    try:
        if p.exists():
            shutil.rmtree(p, onerror=_on_rm_error)
    except OSError:
        pass


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for chunk in iter(lambda: f.read(65536), b''):
            h.update(chunk)
    return h.hexdigest().lower()


def safe_extract_tar(archive: Path, dest: Path):
    dest_res = dest.resolve()
    with tarfile.open(archive, 'r:*') as tf:
        for m in tf.getmembers():
            if m.isdev() or m.isfifo():
                raise SystemExit('unsafe tar device/fifo entry: %s' % m.name)
            target = (dest_res / m.name).resolve()
            if dest_res != target and dest_res not in target.parents:
                raise SystemExit('unsafe tar entry: %s' % m.name)
            if m.issym() or m.islnk():
                if os.path.isabs(m.linkname):
                    raise SystemExit('unsafe tar absolute link: %s -> %s' % (m.name, m.linkname))
                base = target.parent if m.issym() else dest_res
                link_target = (base / m.linkname).resolve()
                if dest_res != link_target and dest_res not in link_target.parents:
                    raise SystemExit('unsafe tar link escape: %s -> %s' % (m.name, m.linkname))
        if sys.version_info >= (3, 12):
            tf.extractall(dest_res, filter='data')
        else:
            tf.extractall(dest_res)


def fetch_and_extract(label: str, url: str, archive_name: str, expected_sha256: str,
                      src_name: str, marker_file: str, force: bool, workdir: Path) -> Path:
    workdir.mkdir(parents=True, exist_ok=True)
    archive = workdir / archive_name
    src_dir = workdir / src_name
    marker = src_dir / '.extracted_ok'

    if force or not archive.is_file():
        print('== download %s ==' % label)
        print('    url : %s' % url)
        req = urllib.request.Request(url, headers={'User-Agent': 'northstar-build-cairo/1.0'})
        tmp_dl = archive.with_suffix('.tmp')
        try:
            with urllib.request.urlopen(req, timeout=180) as resp, open(tmp_dl, 'wb') as out:
                shutil.copyfileobj(resp, out)
            got = sha256_file(tmp_dl)
            if expected_sha256 and got != expected_sha256.lower():
                raise SystemExit('SHA-256 mismatch for %s:\n  expected: %s\n  got     : %s' %
                                 (archive.name, expected_sha256.lower(), got))
            tmp_dl.replace(archive)
            print('    sha256: %s' % got)
        except BaseException:
            if tmp_dl.exists():
                tmp_dl.unlink(missing_ok=True)
            raise
    else:
        got = sha256_file(archive)
        if expected_sha256 and got != expected_sha256.lower():
            raise SystemExit('SHA-256 mismatch for %s:\n  expected: %s\n  got     : %s' %
                             (archive.name, expected_sha256.lower(), got))
        print('    cached %s sha256: %s' % (label, got))

    if force or not (src_dir / marker_file).is_file() or not marker.is_file():
        print('== extract %s ==' % archive.name)
        with tempfile.TemporaryDirectory(prefix='extract-', dir=workdir) as td:
            td_path = Path(td)
            safe_extract_tar(archive, td_path)
            top_dirs = [p for p in td_path.iterdir() if p.is_dir()]
            if len(top_dirs) != 1 or not (top_dirs[0] / marker_file).is_file():
                raise SystemExit('unexpected archive layout in %s' % archive)
            rmtree(src_dir)
            shutil.move(str(top_dirs[0]), str(src_dir))
        marker.write_text('ok\n', encoding='utf-8')
    return src_dir


def run_cmd(cmd, env, cwd=None):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env,
                       capture_output=True, text=True,
                       encoding='utf-8', errors='replace')
    if r.returncode != 0:
        tail = '\n'.join(((r.stdout or '') + '\n' + (r.stderr or '')).splitlines()[-40:])
        raise SystemExit('FAILED: %s\n%s' % (' '.join(str(c) for c in cmd), tail))
    return r


def write_native_ini(workdir: Path, tc: Path, arch: str):
    cc = detect_c_compiler(tc, arch)
    if cc.name == 'gcc.exe':
        return []
    workdir.mkdir(parents=True, exist_ok=True)
    ini = workdir / f'native-{arch}.ini'
    lines = ["[binaries]", f"c = '{cc.as_posix()}'"]
    tools = [('cpp', 'clang++.exe'), ('ar', 'llvm-ar.exe'), ('windres', 'llvm-windres.exe'),
             ('pkg-config', 'pkg-config.exe'), ('cmake', 'cmake.exe')] if cc.name.startswith('clang') else [
             ('cpp', 'g++.exe'), ('ar', 'ar.exe'), ('windres', 'windres.exe'),
             ('pkg-config', 'pkg-config.exe'), ('cmake', 'cmake.exe')]
    for key, name in tools:
        p = tc / 'bin' / name
        if not p.is_file() and name.startswith('llvm-'):
            p = tc / 'bin' / name[5:]
        if p.is_file():
            lines.append(f"{key} = '{p.as_posix()}'")
    ini.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    return ['--native-file', str(ini)]


def _cairo_meson_args(meson, bdir, src_dir, extra_native, prefix=None):
    args = [
        meson, 'setup', str(bdir), str(src_dir),
        '--default-library=static',
        '--buildtype=minsize',
        '-Dc_args=-Os -ffunction-sections -fdata-sections -DNDEBUG',
        '-Dfontconfig=disabled',
        '-Dfreetype=disabled',
        '-Ddwrite=disabled',
        '-Dglib=disabled',
        '-Dtee=disabled',
        '-Dtests=disabled',
        '-Dgtk_doc=false',
        '-Dspectre=disabled',
        '-Dsymbol-lookup=disabled',
        '-Dxcb=disabled',
        '-Dxlib=disabled',
        '-Dquartz=disabled',
        '-Dpng=enabled',
        '-Dzlib=enabled',
    ]
    if prefix is not None:
        args += ['--prefix', prefix.as_posix(), '--libdir', 'lib']
    args += extra_native
    return args


def build_cairo_x64(version: str, expected_sha256: str, force: bool, keep_build: bool, arch: str = 'x64'):
    tc = detect_toolchain(arch)
    env = win_env(tc)
    meson = str(tc / 'bin' / 'meson.exe')
    ninja = str(tc / 'bin' / 'ninja.exe')

    workdir = DEPS_SRC / f'cairo-build-{arch}'
    src_dir = fetch_and_extract(
        f'Cairo {version}', CAIRO_URL_TEMPLATE.format(ver=version),
        f'cairo-{version}.tar.xz', expected_sha256,
        f'cairo-{version}-src', 'meson.build', force, workdir,
    )
    bdir = workdir / 'build'
    out_name = 'build-nofont' if arch == 'x64' else f'build-nofont-{arch}'
    out_lib = DEPS_SRC / f'cairo-{version}' / out_name / 'src' / 'libcairo.a'
    extra_native = write_native_ini(workdir, tc, arch)

    print(f'== build minimal nofont static Cairo {version} ({arch}) ==')
    rmtree(bdir)
    run_cmd(_cairo_meson_args(meson, bdir, src_dir, extra_native), env)
    run_cmd([ninja, '-C', str(bdir), 'src/libcairo.a'], env)

    built_lib = bdir / 'src' / 'libcairo.a'
    if not built_lib.is_file():
        raise SystemExit(f'Cairo build did not produce {built_lib}')
    out_lib.parent.mkdir(parents=True, exist_ok=True)
    tmp_lib = out_lib.with_suffix('.a.tmp')
    shutil.copy2(built_lib, tmp_lib)
    tmp_lib.replace(out_lib)
    if not keep_build:
        rmtree(workdir)
    print('    installed: %s (%.2f MiB)' % (out_lib, out_lib.stat().st_size / (1024 * 1024)))


def build_cairo_x86(version: str, expected_sha256: str, force: bool, keep_build: bool):
    tc = detect_toolchain('x86')
    meson = str(tc / 'bin' / 'meson.exe')
    ninja = str(tc / 'bin' / 'ninja.exe')
    cmake = str(tc / 'bin' / 'cmake.exe')
    gcc = detect_c_compiler(tc, 'x86')

    workdir = DEPS_SRC / 'cairo-build-x86'
    prefix = DEPS_SRC / 'x86-prefix'
    staging = DEPS_SRC / 'x86-prefix.staging'
    rmtree(staging)
    staging.mkdir(parents=True, exist_ok=True)
    extra_native = write_native_ini(workdir, tc, 'x86')
    env = win_env(tc, extra_pkg_config=staging / 'lib' / 'pkgconfig')

    # 1. pixman 0.44.2 (static)
    pix_src = fetch_and_extract(
        f'pixman {PIXMAN_VERSION}', PIXMAN_URL, f'pixman-{PIXMAN_VERSION}.tar.gz',
        PIXMAN_SHA256, f'pixman-{PIXMAN_VERSION}-src', 'meson.build', force, workdir,
    )
    pix_bdir = workdir / 'build-pixman'
    print(f'== build static pixman {PIXMAN_VERSION} (x86) ==')
    rmtree(pix_bdir)
    run_cmd([
        meson, 'setup', str(pix_bdir), str(pix_src),
        '--prefix', staging.as_posix(), '--libdir', 'lib',
        '--default-library=static', '--buildtype=minsize',
        '-Dc_args=-Os -ffunction-sections -fdata-sections -DNDEBUG',
        '-Dtests=disabled', '-Ddemos=disabled', '-Dlibpng=disabled',
        '-Dgtk=disabled', '-Dopenmp=disabled',
        *extra_native,
    ], env)
    run_cmd([ninja, '-C', str(pix_bdir), 'install'], env)

    # 2. libpng 1.6.44 (static)
    png_src = fetch_and_extract(
        f'libpng {LIBPNG_VERSION}', LIBPNG_URL, f'libpng-{LIBPNG_VERSION}.tar.gz',
        LIBPNG_SHA256, f'libpng-{LIBPNG_VERSION}-src', 'CMakeLists.txt', force, workdir,
    )
    png_bdir = workdir / 'build-libpng'
    print(f'== build static libpng {LIBPNG_VERSION} (x86) ==')
    rmtree(png_bdir)
    run_cmd([
        cmake, '-G', 'Ninja', '-S', str(png_src), '-B', str(png_bdir),
        '-DCMAKE_BUILD_TYPE=MinSizeRel',
        '-DCMAKE_MAKE_PROGRAM=' + Path(ninja).as_posix(),
        '-DCMAKE_C_COMPILER=' + gcc.as_posix(),
        '-DCMAKE_INSTALL_PREFIX=' + staging.as_posix(),
        '-DCMAKE_C_FLAGS=-Os -ffunction-sections -fdata-sections -DNDEBUG',
        '-DPNG_SHARED=OFF', '-DPNG_STATIC=ON', '-DPNG_TESTS=OFF', '-DPNG_TOOLS=OFF',
        '-DZLIB_LIBRARY=' + (tc / 'lib' / 'libz.a').as_posix(),
        '-DZLIB_INCLUDE_DIR=' + (tc / 'include').as_posix(),
    ], env)
    run_cmd([cmake, '--build', str(png_bdir), '--parallel', str(max(2, min(8, os.cpu_count() or 4)))], env)
    run_cmd([cmake, '--install', str(png_bdir)], env)
    # Normalize static archive name to libpng16.a if CMake emitted libpng16_static.a
    static_png = staging / 'lib' / 'libpng16_static.a'
    canon_png = staging / 'lib' / 'libpng16.a'
    if static_png.is_file() and not canon_png.is_file():
        shutil.copy2(static_png, canon_png)

    # 3. cairo 1.18.0 (fontless static)
    cairo_src = fetch_and_extract(
        f'Cairo {version}', CAIRO_URL_TEMPLATE.format(ver=version),
        f'cairo-{version}.tar.xz', expected_sha256,
        f'cairo-{version}-src', 'meson.build', force, workdir,
    )
    cairo_bdir = workdir / 'build-cairo'
    print(f'== build minimal nofont static Cairo {version} (x86) ==')
    rmtree(cairo_bdir)
    run_cmd(_cairo_meson_args(meson, cairo_bdir, cairo_src, extra_native, prefix=staging), env)
    run_cmd([ninja, '-C', str(cairo_bdir), 'install'], env)

    for need in ('libcairo.a', 'libpixman-1.a', 'libpng16.a'):
        if not (staging / 'lib' / need).is_file():
            raise SystemExit(f'x86 prefix staging missing lib/{need}')

    # 4. glib 2.82.5 (static) when MSYS2 MINGW32 does not ship mingw-w64-i686-glib2
    #    (MSYS2 dropped i686 glib2 in 2026).
    if not (tc / 'lib' / 'libglib-2.0.a').is_file():
        glib_src = fetch_and_extract(
            f'GLib {GLIB_VERSION}', GLIB_URL, f'glib-{GLIB_VERSION}.tar.xz',
            GLIB_SHA256, f'glib-{GLIB_VERSION}-src', 'meson.build', force, workdir,
        )
        glib_bdir = workdir / 'build-glib'
        print(f'== build static GLib {GLIB_VERSION} (x86) ==')
        rmtree(glib_bdir)
        run_cmd([
            meson, 'setup', str(glib_bdir), str(glib_src),
            '--prefix', staging.as_posix(), '--libdir', 'lib',
            '--default-library=static', '--buildtype=minsize',
            '-Dc_args=-Os -ffunction-sections -fdata-sections -DNDEBUG',
            '-Dtests=false',
            '-Dnls=disabled',
            '-Dlibmount=disabled',
            '-Dintrospection=disabled',
            '-Ddocumentation=false',
            '-Dman-pages=disabled',
            '-Dglib_debug=disabled',
            '-Dglib_assert=false',
            '-Dglib_checks=false',
            *extra_native,
        ], env)
        run_cmd([ninja, '-C', str(glib_bdir), 'install'], env)
        for need in ('libglib-2.0.a', 'libgobject-2.0.a', 'libgmodule-2.0.a'):
            if not (staging / 'lib' / need).is_file():
                raise SystemExit(f'x86 prefix staging missing lib/{need}')

    # 5. Header-only libpsl & curl for offline stubs when MSYS2 MINGW32 omits them
    pc_dir = staging / 'lib' / 'pkgconfig'
    inc_dir = staging / 'include'
    pc_dir.mkdir(parents=True, exist_ok=True)
    inc_dir.mkdir(parents=True, exist_ok=True)

    if not (tc / 'include' / 'libpsl.h').is_file():
        psl_src = fetch_and_extract(
            f'libpsl {LIBPSL_VERSION} (headers)', LIBPSL_URL,
            f'libpsl-{LIBPSL_VERSION}.tar.gz', LIBPSL_SHA256,
            f'libpsl-{LIBPSL_VERSION}-src', 'include/libpsl.h', force, workdir,
        )
        shutil.copy2(psl_src / 'include' / 'libpsl.h', inc_dir / 'libpsl.h')
        (pc_dir / 'libpsl.pc').write_text(
            'prefix=${pcfiledir}/../..\n'
            'includedir=${prefix}/include\n\n'
            'Name: libpsl\n'
            'Description: Public Suffix List headers (offline stub)\n'
            f'Version: {LIBPSL_VERSION}\n'
            'Cflags: -I${includedir}\n'
            'Libs:\n',
            encoding='utf-8',
        )

    if not (tc / 'include' / 'curl' / 'curl.h').is_file():
        curl_src = fetch_and_extract(
            f'curl {CURL_VERSION} (headers)', CURL_URL,
            f'curl-{CURL_VERSION}.tar.xz', CURL_SHA256,
            f'curl-{CURL_VERSION}-src', 'include/curl/curl.h', force, workdir,
        )
        curl_inc = inc_dir / 'curl'
        curl_inc.mkdir(parents=True, exist_ok=True)
        for hdr in sorted((curl_src / 'include' / 'curl').glob('*.h')):
            shutil.copy2(hdr, curl_inc / hdr.name)
        (pc_dir / 'libcurl.pc').write_text(
            'prefix=${pcfiledir}/../..\n'
            'includedir=${prefix}/include\n\n'
            'Name: libcurl\n'
            'Description: libcurl headers (offline stub)\n'
            f'Version: {CURL_VERSION}\n'
            'Cflags: -I${includedir}\n'
            'Libs:\n',
            encoding='utf-8',
        )

    # Rewrite any staged prefix paths inside .pc files to portable ${pcfiledir}/../..
    if pc_dir.is_dir():
        stg_posix = staging.as_posix()
        for pc in pc_dir.glob('*.pc'):
            txt = pc.read_text(encoding='utf-8', errors='replace')
            txt = txt.replace(stg_posix, '${pcfiledir}/../..')
            pc.write_text(txt, encoding='utf-8')

    backup = DEPS_SRC / 'x86-prefix.old'
    rmtree(backup)
    if prefix.exists():
        prefix.rename(backup)
    staging.rename(prefix)
    rmtree(backup)
    if not keep_build:
        rmtree(workdir)
    print('    installed: %s (libcairo.a %.2f MiB)' % (
        prefix, (prefix / 'lib' / 'libcairo.a').stat().st_size / (1024 * 1024)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--arch', choices=['x64', 'x86', 'arm64', 'all'], default='x64')
    ap.add_argument('--version', default=DEFAULT_VERSION)
    ap.add_argument('--sha256', default=DEFAULT_SHA256)
    ap.add_argument('--force', action='store_true')
    ap.add_argument('--keep-build', action='store_true')
    args = ap.parse_args()
    if not IS_WIN:
        print('skip: Linux/macOS builds link system Cairo directly.')
        return
    arches = ['x64', 'x86'] if args.arch == 'all' else [args.arch]
    for arch in arches:
        if arch in ('x64', 'arm64'):
            build_cairo_x64(args.version, args.sha256, args.force, args.keep_build, arch=arch)
        else:
            build_cairo_x86(args.version, args.sha256, args.force, args.keep_build)


if __name__ == '__main__':
    main()
