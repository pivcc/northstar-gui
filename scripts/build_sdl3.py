#!/usr/bin/env python3
"""Build minimal static SDL3 (Video + Events + IME only) for Northstar GUI.

Produces:
    deps/sdl3-x64/{include/SDL3/*.h, lib/libSDL3.a} (under build/deps/)
    deps/sdl3-x86/{include/SDL3/*.h, lib/libSDL3.a} (under build/deps/)

All unused subsystems (Audio, Render, GPU, Camera, OpenGL, Vulkan,
DirectX, Joystick, Haptic, HIDAPI, Sensor, Power, Filesystem, Storage,
Locale, Misc) are disabled so the linked exe stays compact and imports
zero third-party DLLs.

Usage:
    python scripts/build_sdl3.py --arch=x64
    python scripts/build_sdl3.py --arch=all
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

DEFAULT_VERSION = '3.4.22'
DEFAULT_SHA256 = '60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427'
URL_TEMPLATE = 'https://github.com/libsdl-org/SDL/releases/download/release-{ver}/SDL3-{ver}.tar.gz'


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
        for exe in ('i686-w64-mingw32-gcc.exe', 'gcc.exe', 'cmake.exe'):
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
        for exe in ('clang.exe', 'cmake.exe'):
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


def win_env(tc: Path) -> dict:
    env = os.environ.copy()
    env['PATH'] = str(tc / 'bin').replace('/', '\\') + ';' + env.get('PATH', '')
    tmp = env.get('TEMP') or r'C:\Windows\Temp'
    if (':' not in tmp) or ('/' in tmp and '\\' not in tmp):
        tmp = r'C:\Windows\Temp'
    env['TEMP'] = env['TMP'] = env['TMPDIR'] = tmp
    env['LC_ALL'] = 'C.UTF-8'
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


def ensure_source(version: str, expected_sha256: str, force: bool) -> Path:
    DEPS_SRC.mkdir(parents=True, exist_ok=True)
    archive = DEPS_SRC / ('SDL3-%s.tar.gz' % version)
    src_dir = DEPS_SRC / ('SDL3-%s' % version)
    marker = src_dir / '.extracted_ok'

    if force or not archive.is_file():
        url = URL_TEMPLATE.format(ver=version)
        print('== download SDL3 %s ==' % version)
        print('    url : %s' % url)
        req = urllib.request.Request(url, headers={'User-Agent': 'northstar-build-sdl3/1.0'})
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
        print('    cached sha256: %s' % got)

    if force or not (src_dir / 'CMakeLists.txt').is_file() or not marker.is_file():
        print('== extract %s ==' % archive.name)
        with tempfile.TemporaryDirectory(prefix='sdl3-extract-', dir=DEPS_SRC) as td:
            td_path = Path(td)
            safe_extract_tar(archive, td_path)
            top_dirs = [p for p in td_path.iterdir() if p.is_dir()]
            if len(top_dirs) != 1 or not (top_dirs[0] / 'CMakeLists.txt').is_file():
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


def detect_build_tool(tc: Path, name: str) -> Path:
    cands = [tc / 'bin' / name]
    if os.environ.get('NS_UCRT'):
        cands.append(Path(os.environ['NS_UCRT']) / 'bin' / name)
    cands += [Path(r'C:/msys64/ucrt64/bin') / name, Path(r'C:/msys64/mingw64/bin') / name]
    found = shutil.which(name)
    if found:
        cands.append(Path(found))
    for c in cands:
        if c.is_file():
            return c
    raise SystemExit('missing build tool %s (checked %s)' % (name, ', '.join(str(c) for c in cands)))


def build_arch(arch: str, src_dir: Path, keep_build: bool):
    tc = detect_toolchain(arch)
    env = win_env(tc)
    bdir = DEPS_SRC / ('sdl3-build-' + arch)
    prefix = DEPS_SRC / ('sdl3-' + arch)
    staging = DEPS_SRC / ('sdl3-' + arch + '.staging')
    cmake = detect_build_tool(tc, 'cmake.exe')
    ninja = detect_build_tool(tc, 'ninja.exe')
    gcc = detect_c_compiler(tc, arch)

    if ninja.parent != tc / 'bin':
        env['PATH'] = env['PATH'] + ';' + str(ninja.parent).replace('/', '\\')

    print('== build minimal static SDL3 (%s) ==' % arch)
    rmtree(bdir)
    rmtree(staging)

    jobs = max(2, min(8, os.cpu_count() or 4))
    cmake_args = [
        cmake, '-G', 'Ninja',
        '-S', src_dir,
        '-B', bdir,
        '-DCMAKE_BUILD_TYPE=MinSizeRel',
        '-DCMAKE_MAKE_PROGRAM=' + ninja.as_posix(),
        '-DCMAKE_C_COMPILER=' + gcc.as_posix(),
        '-DCMAKE_INSTALL_PREFIX=' + staging.as_posix(),
        '-DCMAKE_C_FLAGS=-Os -ffunction-sections -fdata-sections -DNDEBUG',
        '-DSDL_SHARED=OFF',
        '-DSDL_STATIC=ON',
        '-DSDL_TESTS=OFF',
        '-DSDL_EXAMPLES=OFF',
        '-DSDL_INSTALL_TESTS=OFF',
        '-DSDL_VIDEO=ON',
        '-DSDL_AUDIO=OFF',
        '-DSDL_RENDER=OFF',
        '-DSDL_GPU=OFF',
        '-DSDL_CAMERA=OFF',
        '-DSDL_DIALOG=ON',
        '-DSDL_TRAY=ON',
        '-DSDL_JOYSTICK=OFF',
        '-DSDL_HAPTIC=OFF',
        '-DSDL_HIDAPI=OFF',
        '-DSDL_SENSOR=OFF',
        '-DSDL_POWER=OFF',
        '-DSDL_FILESYSTEM=OFF',
        '-DSDL_STORAGE=OFF',
        '-DSDL_OPENGL=OFF',
        '-DSDL_OPENGLES=OFF',
        '-DSDL_VULKAN=OFF',
        '-DSDL_DIRECTX=OFF',
        '-DSDL_OFFSCREEN=OFF',
        '-DSDL_DUMMYVIDEO=OFF',
        '-DSDL_VIDEO_DRIVER_OFFSCREEN=OFF',
        '-DSDL_VIDEO_DRIVER_DUMMY=OFF',
        '-DSDL_LOCALE=OFF',
        '-DSDL_MISC=OFF',
        '-DSDL_SYSTEM_ICONV=OFF',
    ]
    run_cmd(cmake_args, env)
    run_cmd([cmake, '--build', bdir, '--parallel', str(jobs)], env)
    run_cmd([cmake, '--install', bdir], env)

    lib_a = staging / 'lib' / 'libSDL3.a'
    hdr = staging / 'include' / 'SDL3' / 'SDL.h'
    if not lib_a.is_file() or not hdr.is_file():
        raise SystemExit('SDL3 staging incomplete: %s / %s' % (lib_a, hdr))

    # Install cleanly into build/deps/sdl3-<arch>/{include/SDL3, lib/libSDL3.a}
    rmtree(prefix)
    (prefix / 'include').mkdir(parents=True, exist_ok=True)
    (prefix / 'lib').mkdir(parents=True, exist_ok=True)
    shutil.copytree(staging / 'include' / 'SDL3', prefix / 'include' / 'SDL3')
    shutil.copy2(lib_a, prefix / 'lib' / 'libSDL3.a')
    rmtree(staging)
    if not keep_build:
        rmtree(bdir)
    print('    installed: %s (%.2f MiB)' % (prefix / 'lib' / 'libSDL3.a',
                                            (prefix / 'lib' / 'libSDL3.a').stat().st_size / (1024 * 1024)))


def build_arch_linux(arch: str, src_dir: Path, keep_build: bool, build_root: Path):
    cmake = shutil.which('cmake')
    ninja = shutil.which('ninja')
    cc = shutil.which('gcc') or shutil.which('cc')
    if not cmake or not ninja or not cc:
        raise SystemExit('Linux SDL3 build requires cmake, ninja, and gcc (missing one of them)')

    bdir = build_root / ('sdl3-build-linux-' + arch)
    prefix = DEPS_SRC / ('sdl3-linux-' + arch)
    staging = build_root / ('sdl3-linux-' + arch + '.staging')

    env = os.environ.copy()
    env['LC_ALL'] = 'C.UTF-8'

    print('== build minimal static SDL3 (linux/%s, WAYLAND_SHARED/X11_SHARED) ==' % arch)
    rmtree(bdir)
    rmtree(staging)

    # Extract source to fast local build_root when DEPS_SRC is on /mnt/* (WSL 9p)
    local_src = src_dir
    if str(src_dir).startswith('/mnt/'):
        local_src = build_root / ('sdl3-src-' + src_dir.name)
        if not (local_src / 'CMakeLists.txt').is_file():
            rmtree(local_src)
            print('    copying source to local cache: %s' % local_src)
            shutil.copytree(src_dir, local_src)

    jobs = max(2, min(8, os.cpu_count() or 4))
    cmake_args = [
        cmake, '-G', 'Ninja',
        '-S', local_src,
        '-B', bdir,
        '-DCMAKE_BUILD_TYPE=MinSizeRel',
        '-DCMAKE_MAKE_PROGRAM=' + ninja,
        '-DCMAKE_C_COMPILER=' + cc,
        '-DCMAKE_INSTALL_PREFIX=' + str(staging),
        '-DCMAKE_POSITION_INDEPENDENT_CODE=ON',
        '-DCMAKE_C_FLAGS=-Os -ffunction-sections -fdata-sections -DNDEBUG',
        '-DSDL_SHARED=OFF',
        '-DSDL_STATIC=ON',
        '-DSDL_TESTS=OFF',
        '-DSDL_EXAMPLES=OFF',
        '-DSDL_INSTALL_TESTS=OFF',
        '-DSDL_VIDEO=ON',
        '-DSDL_AUDIO=OFF',
        '-DSDL_RENDER=OFF',
        '-DSDL_GPU=OFF',
        '-DSDL_CAMERA=OFF',
        '-DSDL_DIALOG=ON',
        '-DSDL_TRAY=ON',
        '-DSDL_JOYSTICK=OFF',
        '-DSDL_HAPTIC=OFF',
        '-DSDL_HIDAPI=OFF',
        '-DSDL_SENSOR=OFF',
        '-DSDL_POWER=OFF',
        '-DSDL_FILESYSTEM=OFF',
        '-DSDL_STORAGE=OFF',
        '-DSDL_OPENGL=OFF',
        '-DSDL_OPENGLES=OFF',
        '-DSDL_VULKAN=OFF',
        '-DSDL_OFFSCREEN=ON',
        '-DSDL_DUMMYVIDEO=OFF',
        '-DSDL_WAYLAND=ON',
        '-DSDL_WAYLAND_SHARED=ON',
        '-DSDL_X11=ON',
        '-DSDL_X11_SHARED=ON',
        '-DSDL_X11_XTEST=OFF',
        '-DSDL_DBUS=ON',
        '-DSDL_IBUS=ON',
        '-DSDL_LOCALE=OFF',
        '-DSDL_MISC=OFF',
        '-DSDL_SYSTEM_ICONV=OFF',
    ]
    run_cmd(cmake_args, env)
    run_cmd([cmake, '--build', bdir, '--parallel', str(jobs)], env)
    run_cmd([cmake, '--install', bdir], env)

    lib_a = staging / 'lib' / 'libSDL3.a'
    hdr = staging / 'include' / 'SDL3' / 'SDL.h'
    if not lib_a.is_file() or not hdr.is_file():
        raise SystemExit('SDL3 Linux staging incomplete: %s / %s' % (lib_a, hdr))

    rmtree(prefix)
    (prefix / 'include').mkdir(parents=True, exist_ok=True)
    (prefix / 'lib').mkdir(parents=True, exist_ok=True)
    shutil.copytree(staging / 'include' / 'SDL3', prefix / 'include' / 'SDL3')
    shutil.copy2(lib_a, prefix / 'lib' / 'libSDL3.a')
    rmtree(staging)
    if not keep_build:
        rmtree(bdir)
    print('    installed: %s (%.2f MiB)' % (prefix / 'lib' / 'libSDL3.a',
                                            (prefix / 'lib' / 'libSDL3.a').stat().st_size / (1024 * 1024)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--arch', choices=['x64', 'x86', 'arm64', 'all'], default='x64')
    ap.add_argument('--version', default=DEFAULT_VERSION)
    ap.add_argument('--sha256', default=DEFAULT_SHA256)
    ap.add_argument('--force', action='store_true')
    ap.add_argument('--keep-build', action='store_true')
    ap.add_argument('--build-root', default='')
    args = ap.parse_args()

    src_dir = ensure_source(args.version, args.sha256, args.force)
    if IS_WIN:
        archs = ['x64', 'x86'] if args.arch == 'all' else [args.arch]
        for a in archs:
            build_arch(a, src_dir, args.keep_build)
    else:
        build_root = Path(args.build_root).resolve() if args.build_root else Path(tempfile.gettempdir())
        build_root.mkdir(parents=True, exist_ok=True)
        if args.arch not in ('x64', 'arm64'):
            raise SystemExit('Linux minimal static SDL3 build currently supports --arch=x64 or --arch=arm64 only')
        build_arch_linux(args.arch, src_dir, args.keep_build, build_root)


if __name__ == '__main__':
    main()
