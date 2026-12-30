#!/usr/bin/env python3
"""Build driver: synthesize stage from the read-only official snapshot + the
local overlay, then build / verify / deliver.

Why Python instead of a shell script: the MSYS2 bash environment gives native
Windows tools POSIX TEMP/TMP paths (cmake.exe then cannot create CMakeCache.txt)
and the IDE intercepts `rm -rf`. Python gives exact control over the child
environment and does its own filesystem work.

Usage:
    python scripts/build.py --doctor
    python scripts/build.py --fetch-subprojects
    python scripts/build.py --target=offline --verify
    python scripts/build.py --target=offline --opt=s --lto --verify
    python scripts/build.py --bootstrap --target=offline --verify --export-sdk
    python scripts/build.py --target=baseline
"""
import argparse
import configparser
import hashlib
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
import zlib
from pathlib import Path

for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, 'reconfigure'):
        _stream.reconfigure(encoding='utf-8', errors='replace')

# --- portable paths -------------------------------------------------------
# ROOT is derived from this file's location (…/scripts/build.py -> project root),
# so the workspace can live on any drive/dir without editing this script.
ROOT = Path(__file__).resolve().parents[1]
IS_WIN = sys.platform == 'win32'
HOST_OS = 'win' if IS_WIN else ('darwin' if sys.platform == 'darwin' else 'linux')
BUILD_ROOT = Path(os.environ['NS_BUILD_DIR']).resolve() if os.environ.get('NS_BUILD_DIR') else ROOT


def _detect_ucrt():
    """Locate the MSYS2 UCRT64 toolchain root.

    Order: $NS_UCRT, then the standard install paths, then the parent of a
    meson.exe found on PATH. Falls back to the conventional location so that
    `--doctor` can still report what is missing instead of crashing.
    """
    cands = []
    envd = os.environ.get('NS_UCRT')
    if envd:
        cands.append(Path(envd))
    cands += [Path(r'C:/msys64/ucrt64'), Path(r'C:/msys64/mingw64')]
    for exe in ('meson.exe', 'meson'):
        p = shutil.which(exe)
        if p:
            cands.append(Path(p).resolve().parent.parent)
    for c in cands:
        if (c / 'bin' / 'meson.exe').is_file():
            return c
    return Path(r'C:/msys64/ucrt64')


def _detect_c_compiler(tc, arch='x64'):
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


def _tc_tool(tc, name):
    """Locate a toolchain binary in tc/bin, falling back to llvm-<name> on CLANGARM64."""
    p = tc / 'bin' / name
    if p.is_file():
        return p
    lp = tc / 'bin' / ('llvm-' + name)
    if lp.is_file():
        return lp
    return p


def _detect_mingw32():
    """Locate the MSYS2 MinGW32 (32-bit i686) toolchain root."""
    cands = []
    envd = os.environ.get('NS_MINGW32')
    if envd:
        cands.append(Path(envd))
    cands += [Path(r'C:/msys64/mingw32')]
    for exe in ('i686-w64-mingw32-gcc.exe', 'gcc.exe', 'meson.exe'):
        p = shutil.which(exe)
        if p:
            cands.append(Path(p).resolve().parent.parent)
    cands.append(Path(sys.executable).resolve().parent.parent)
    for c in cands:
        if (c / 'bin' / 'i686-w64-mingw32-gcc.exe').is_file() or (
            'mingw32' in str(c).lower() and _detect_c_compiler(c, 'x86').is_file()
        ):
            return c
    return Path(r'C:/msys64/mingw32')


def _detect_clangarm64():
    """Locate the MSYS2 CLANGARM64 (Windows ARM64) toolchain root."""
    cands = []
    envd = os.environ.get('NS_CLANGARM64')
    if envd:
        cands.append(Path(envd))
    cands += [Path(r'C:/msys64/clangarm64')]
    for exe in ('clang.exe', 'meson.exe'):
        p = shutil.which(exe)
        if p:
            cands.append(Path(p).resolve().parent.parent)
    for c in cands:
        if (c / 'bin' / 'clang.exe').is_file():
            return c
    return Path(r'C:/msys64/clangarm64')


UCRT = _detect_ucrt()
MINGW32 = _detect_mingw32()
CLANGARM64 = _detect_clangarm64()
DEPS = ROOT / 'build' / 'deps'
X86_PREFIX = DEPS / 'x86-prefix'


def toolchain_root(arch='x64'):
    if arch == 'x86':
        return MINGW32
    if arch == 'arm64' and IS_WIN:
        return CLANGARM64
    return UCRT


def build_dir_for(target, arch='x64', use_lto=False, semi_static=False):
    name = 'build-' + target
    if not IS_WIN:
        name += '-' + HOST_OS
    if semi_static and not IS_WIN:
        name += '-semistatic'
    if arch in ('x86', 'arm64'):
        name += '-' + arch
    if use_lto:
        name += '-lto'
    return (BUILD_ROOT / 'out' if BUILD_ROOT != ROOT else ART) / name
UPSTREAM = ROOT / 'upstream'
OVERLAY = ROOT / 'overlay'
BUILD_OUT = ROOT / 'build'
STAGE = BUILD_OUT / 'stage'            # under build/ by default; override via --build-root
ART = BUILD_OUT
FIXTURE_INDEX = ROOT / 'tests' / 'fixtures' / 'index.html'
DIST = ROOT / 'dist'                    # delivery output (single-exe package)
EXPECT_MD5 = '97F93B16FC6E2D9FF15CDA033F3B6516'
EXPECT_MD5_LINUX = '72ABF09FA01D9E04CD5216B5573E1AFC'
EXPECT_MD5_DARWIN = {
    'arm64': '9CC0452415D1AF17BFBFD1508EFE3F1A',
    'x64': '0C57CD40329F78DC3FA8841B9A4D1AA3',
}
EXPECT_MD5_OVERRIDE = None

# Core subprojects required for the offline/lite build (pdfjs-dist and wamr are
# disabled by default in setup_and_build).
REQUIRED_SUBPROJECTS = {'lexbor', 'quickjs', 'wuffs'}

# Everything not listed here comes verbatim from the official snapshot.
OVERLAY_FILES = [
    'meson.build', 'meson.options', 'src/meson.build',
    'src/lite', 'src/text_dwrite',
    'src/offline_net_shim.c', 'src/offline_stubs.c',
    'src/gio_shim.c', 'src/no_sqlite_stubs.c',
    'deps-lite/src',
]

# Phase 2 result: the delivery (offline) build needs ZERO official source
# hooks. Shadow headers cover ns_pango.h, and the offline GTask is gio_shim.c's
# inline implementation (completion is dispatched on the calling thread), so
# upstream engine.c works without modification.
HOOKS_BY_TARGET = {
    'offline': [],
    'lite': [],
}


def win_env(arch='x64'):
    """Native environment for meson / ninja / cmake (adds MSYS2 bin on Windows)."""
    env = os.environ.copy()
    if not IS_WIN:
        env['LC_ALL'] = 'C.UTF-8'
        return env
    tc = toolchain_root(arch)
    env['PATH'] = str(tc / 'bin').replace('/', '\\') + ';' + env.get('PATH', '')
    if arch == 'x86':
        env['PKG_CONFIG_PATH'] = (
            (X86_PREFIX / 'lib/pkgconfig').as_posix() + ';' +
            (tc / 'lib/pkgconfig').as_posix()
        )
    # Use a real Windows temp dir; MSYS2-style POSIX TEMP breaks native cmake.
    tmp = env.get('TEMP') or r'C:\Windows\Temp'
    if (':' not in tmp) or ('/' in tmp and '\\' not in tmp):
        tmp = r'C:\Windows\Temp'
    env['TEMP'] = env['TMP'] = env['TMPDIR'] = tmp
    home = env.get('USERPROFILE') or ('C:\\Users\\' + os.environ.get('USERNAME', 'user'))
    env['USERPROFILE'] = home.replace('/', '\\')
    env['HOME'] = env['USERPROFILE'].replace('\\', '/')
    env['LOCALAPPDATA'] = env['USERPROFILE'] + r'\AppData\Local'
    env['LC_ALL'] = 'C.UTF-8'
    return env


def run(cmd, cwd=None, env=None, check=True, capture=True):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env or win_env(),
                       capture_output=capture, text=True,
                       encoding='utf-8', errors='replace')
    if check and r.returncode != 0:
        tail = '\n'.join((r.stderr or r.stdout or '').splitlines()[-35:])
        raise SystemExit('FAILED: %s\n%s' % (' '.join(str(c) for c in cmd), tail))
    return r


def md5(p):
    return hashlib.md5(Path(p).read_bytes()).hexdigest().upper()


def sha256(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for chunk in iter(lambda: f.read(65536), b''):
            h.update(chunk)
    return h.hexdigest().lower()


def _on_rm_error(func, path, _exc_info):
    try:
        os.chmod(path, stat.S_IWRITE)
        func(path)
    except OSError:
        pass


def copy_rel(rel, src_root, dst_root):
    src, dst = src_root / rel, dst_root / rel
    if not src.exists():
        raise SystemExit('overlay MISSING: %s' % rel)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if src.is_dir():
        if dst.exists():
            shutil.rmtree(dst, onerror=_on_rm_error)
        shutil.copytree(src, dst, symlinks=True)
    else:
        shutil.copy2(src, dst)


def rmtree(p):
    """Best effort. Handles read-only files on Windows and falls back cleanly
    if an IDE shim intercepts shutil.rmtree."""
    try:
        if Path(p).exists():
            shutil.rmtree(p, onerror=_on_rm_error)
    except OSError:
        pass


def _safe_extract_zip(zf, dest):
    dest_res = Path(dest).resolve()
    for info in zf.infolist():
        target = (dest_res / info.filename).resolve()
        if dest_res != target and dest_res not in target.parents:
            raise SystemExit('unsafe zip entry: %s' % info.filename)
    zf.extractall(dest_res)


def _safe_extract_tar(tf, dest):
    dest_res = Path(dest).resolve()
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


def _download_file(url, dest):
    print('    download : %s' % url)
    req = urllib.request.Request(url, headers={'User-Agent': 'northstar-build/1.0'})
    with urllib.request.urlopen(req, timeout=120) as resp, open(dest, 'wb') as out:
        shutil.copyfileobj(resp, out)


def _wrap_download_url(section_type, cfg):
    if section_type == 'wrap-git':
        url = cfg['url'].strip()
        rev = cfg['revision'].strip()
        m = re.match(r'^https://github\.com/([^/]+)/([^/]+?)(?:\.git)?$', url)
        if m:
            org, repo = m.group(1), m.group(2)
            return 'https://codeload.github.com/%s/%s/zip/%s' % (org, repo, rev), 'zip'
        raise SystemExit('unsupported wrap-git url (expected github.com): %s' % url)
    if section_type == 'wrap-file':
        url = cfg['source_url'].strip()
        # Use codeload mirror for github archive URLs when possible (avoids git/TLS resets).
        m = re.match(r'^https://github\.com/([^/]+)/([^/]+)/archive/(.+)$', url)
        if m and url.endswith('.tar.gz'):
            org, repo, rest = m.group(1), m.group(2), m.group(3)
            rest_no_ext = rest[:-len('.tar.gz')]
            url = 'https://codeload.github.com/%s/%s/tar.gz/%s' % (org, repo, rest_no_ext)
        low = url.lower()
        kind = 'tar' if (low.endswith(('.tar.gz', '.tgz', '.tar.xz', '.tar.bz2'))
                         or '/tar.gz/' in low) else 'zip'
        return url, kind
    raise SystemExit('unsupported wrap type: %s' % section_type)


def _subproject_dirs(include_optional=False):
    """Return expected materialized subproject directories parsed from .wrap files."""
    sub_root = UPSTREAM / 'subprojects'
    out = []
    for wrap in sorted(sub_root.glob('*.wrap')):
        if not include_optional and wrap.stem not in REQUIRED_SUBPROJECTS:
            continue
        cp = configparser.ConfigParser(interpolation=None)
        cp.read(wrap, encoding='utf-8')
        sec = 'wrap-git' if cp.has_section('wrap-git') else (
            'wrap-file' if cp.has_section('wrap-file') else None)
        if not sec:
            continue
        cfg = cp[sec]
        dirname = cfg.get('directory', wrap.stem).strip()
        out.append((wrap, sec, cfg, sub_root / dirname))
    return out


def _find_git():
    if IS_WIN:
        # Prefer native Git for Windows over MSYS2/Cygwin git, because MSYS2
        # git expects POSIX GIT_CEILING_DIRECTORIES and can silently no-op on
        # Windows paths passed to `git apply`.
        for cand in (Path(r'C:/Program Files/Git/cmd/git.exe'),
                     Path(r'C:/Program Files/Git/bin/git.exe')):
            if cand.is_file():
                return str(cand)
    p = shutil.which('git') or shutil.which('git.exe')
    if p:
        return p
    if IS_WIN:
        for cand in (UCRT / 'bin' / 'git.exe',
                     Path(r'C:/msys64/usr/bin/git.exe')):
            if cand.is_file():
                return str(cand)
    return 'git'


def _git_ceiling_path(git_exe, path):
    p = Path(path).resolve()
    norm = str(git_exe).replace('\\', '/').lower()
    if IS_WIN and ('msys' in norm or '/usr/bin/' in norm) and p.drive:
        drive = p.drive[0].lower()
        return '/' + drive + p.as_posix()[2:]
    return str(p)


def _git_apply(git_exe, pfile, cwd, label):
    patch_env = win_env()
    patch_env['GIT_CEILING_DIRECTORIES'] = _git_ceiling_path(git_exe, Path(cwd).parent)
    res = run([git_exe, 'apply', '--whitespace=nowarn', '-v', str(Path(pfile).resolve())],
              cwd=cwd, env=patch_env)
    combined = (res.stdout or '') + (res.stderr or '')
    if 'Skipped patch' in combined or 'Applied patch' not in combined:
        raise SystemExit('patch did not apply for %s (%s):\n%s' %
                         (label, Path(pfile).name, combined.strip()))
    return res


def fetch_subprojects(force=False, include_optional=False):
    """Materialize upstream/subprojects/{lexbor,quickjs,wuffs-*} via HTTPS
    codeload archives and apply official packagefiles + diff_files patches."""
    print('== fetch-subprojects ==')
    sub_root = UPSTREAM / 'subprojects'
    pkg_root = sub_root / 'packagefiles'
    if not sub_root.is_dir():
        raise SystemExit('missing %s' % sub_root)

    git_exe = _find_git()
    for wrap, sec, cfg, target_dir in _subproject_dirs(include_optional=include_optional):
        if target_dir.is_dir() and not force:
            print('  [SKIP] %s already materialized (use --force to re-fetch)' % target_dir.name)
            continue
        print('  [FETCH] %s -> %s' % (wrap.name, target_dir.name))
        url, kind = _wrap_download_url(sec, cfg)
        with tempfile.TemporaryDirectory(prefix='ns-subproj-') as td:
            td_path = Path(td)
            archive = td_path / ('src.zip' if kind == 'zip' else 'src.tar.gz')
            _download_file(url, archive)
            want_hash = cfg.get('source_hash', '').strip().lower()
            if want_hash:
                got_hash = sha256(archive)
                if got_hash != want_hash:
                    raise SystemExit('SHA-256 mismatch for %s: expected %s, got %s' %
                                     (wrap.name, want_hash, got_hash))
                print('    sha256   : OK')
            extract_dir = td_path / 'extract'
            extract_dir.mkdir()
            if kind == 'zip':
                with zipfile.ZipFile(archive, 'r') as zf:
                    _safe_extract_zip(zf, extract_dir)
            else:
                with tarfile.open(archive, 'r:*') as tf:
                    _safe_extract_tar(tf, extract_dir)
            lead_missing = cfg.get('lead_directory_missing', '').strip().lower() in ('true', '1', 'yes')
            if lead_missing:
                src_tree = extract_dir
            else:
                entries = [p for p in extract_dir.iterdir() if p.is_dir()]
                if len(entries) != 1:
                    raise SystemExit('unexpected archive layout for %s' % wrap.name)
                src_tree = entries[0]
            rmtree(target_dir)
            shutil.copytree(src_tree, target_dir, dirs_exist_ok=True, symlinks=True)

        patch_dir_name = cfg.get('patch_directory', '').strip()
        if patch_dir_name:
            patch_dir = pkg_root / patch_dir_name
            if patch_dir.is_dir():
                shutil.copytree(patch_dir, target_dir, dirs_exist_ok=True, symlinks=True)
                print('    overlay  : packagefiles/%s' % patch_dir_name)

        diff_raw = cfg.get('diff_files', '').strip()
        if diff_raw:
            diffs = [d.strip() for d in diff_raw.split(',') if d.strip()]
            for dname in diffs:
                pfile = pkg_root / dname
                if not pfile.is_file():
                    raise SystemExit('missing diff file: %s' % pfile)
                _git_apply(git_exe, pfile, target_dir, target_dir.name)
            print('    patches  : %d applied' % len(diffs))

    print('== fetch-subprojects: DONE ==')


def apply_stage_patches():
    """Apply upgrade-safe .patch files from overlay/patches/ to STAGE only
    (UPSTREAM remains strictly read-only). Returns list of patched relpaths."""
    patched = []
    patches_dir = OVERLAY / 'patches'
    if not patches_dir.is_dir():
        return patched
    git_exe = _find_git()
    for pfile in sorted(patches_dir.glob('*.patch')):
        text = pfile.read_text(encoding='utf-8')
        targets = []
        for m in re.finditer(r'^\+\+\+\s+b/(.+)$', text, re.M):
            t = m.group(1).strip()
            if t != '/dev/null' and t not in targets:
                targets.append(t)
        _git_apply(git_exe, pfile, STAGE, 'stage')
        for t in targets:
            if t not in patched:
                patched.append(t)
        print('    patched stage: %s (%s)' % (pfile.name, ', '.join(targets)))
    return patched


def stage_sync(hooks, use_dwrite=True):
    print('== [1/6] synthesize stage ==')
    print('    upstream : %s (read-only)' % UPSTREAM)
    print('    overlay  : %s' % OVERLAY)
    print('    stage    : %s' % STAGE)
    rmtree(STAGE)
    STAGE.mkdir(parents=True, exist_ok=True)
    IGNORE = shutil.ignore_patterns('.git', '.gitignore', '.gitattributes',
                                    '.gitmodules', 'build', 'builddir*',
                                    '__pycache__', '*.pyc')
    shutil.copytree(UPSTREAM, STAGE, dirs_exist_ok=True, symlinks=True,
                    ignore=IGNORE)
    for stale in ('meson_options.txt', 'src/uchardet.h'):
        sp = STAGE / stale
        if sp.is_file():
            sp.unlink()
    for rel in OVERLAY_FILES + hooks:
        copy_rel(rel, OVERLAY, STAGE)
    # Shadow headers ONLY replace official web-text-lib headers for the
    # Windows DirectWrite backend; Linux/macOS pango builds need the real ones.
    if use_dwrite:
        sh = OVERLAY / 'include/web-text-lib'
        if sh.is_dir():
            shutil.copytree(sh, STAGE / 'src/web-text-lib', dirs_exist_ok=True)
    patched = apply_stage_patches()
    all_exempt = list(hooks) + patched
    print('    stage ready (official .c/.h untouched except %d hooks, %d stage patches)' %
          (len(hooks), len(patched)))
    verify_official_sources(all_exempt, use_dwrite=use_dwrite)


def verify_official_sources(hooks, use_dwrite=True):
    """Prove every official .c/.h in the stage tree is byte-identical to
    upstream, except explicitly listed hooks, stage patches, and (on dwrite
    builds only) the two web-text-lib shadow headers."""
    checked = 0
    for src in sorted(UPSTREAM.rglob('*')):
        if not src.is_file() or src.suffix not in ('.c', '.h'):
            continue
        if '.git' in src.parts or 'subprojects' in src.parts:
            continue
        rel = src.relative_to(UPSTREAM).as_posix()
        dst = STAGE / rel
        if use_dwrite and rel in ('src/web-text-lib/pangocairo.h',
                                  'src/web-text-lib/pangofc-fontmap.h'):
            continue
        if rel in hooks:
            continue
        if not dst.is_file():
            raise SystemExit('stage MISSING official source: %s' % rel)
        if md5(src) != md5(dst):
            raise SystemExit('stage DIVERGES from upstream: %s' % rel)
        checked += 1
    print('    verified: %d official .c/.h byte-identical to upstream' % checked)


def setup_and_build(target, offline, hooks, opt='s', use_lto=False, arch='x64', semi_static=False, http_backend='system'):
    env = win_env(arch)
    build = build_dir_for(target, arch=arch, use_lto=use_lto, semi_static=semi_static)
    use_dwrite = IS_WIN
    text_backend = 'dwrite' if use_dwrite else 'pango'
    exe_name = 'northstar-gui.exe' if IS_WIN else 'northstar-gui'
    print('== [2/6] meson setup (os=%s, arch=%s, text=%s, opt=%s, lto=%s, semi_static=%s, http=%s) ==' %
          (HOST_OS, arch, text_backend, opt, use_lto, semi_static, http_backend))
    ART.mkdir(exist_ok=True)
    build.parent.mkdir(parents=True, exist_ok=True)
    opts = ['-Dtext_backend=' + text_backend,
            '-Doffline=%s' % str(offline).lower(),
            '-Dhttp_backend=%s' % http_backend,
            '-Doptimization=%s' % opt,
            '-Db_lto=%s' % ('true' if use_lto else 'false'),
            '-Dwasm=disabled', '-Dav1=disabled',
            '-Dvp9=disabled', '-Dh264=disabled', '-Dgstreamer=disabled',
            '-Dmediafoundation=disabled', '-Davif=disabled', '-Daudio=disabled',
            '-Dpdfjs=disabled', '-Dwebgl=disabled']
    if IS_WIN:
        tc = toolchain_root(arch)
        sdl3_prefix = DEPS / ('sdl3-' + arch)
        sdl3_inc = sdl3_prefix / 'include'
        sdl3_lib = sdl3_prefix / 'lib/libSDL3.a'
        if not sdl3_lib.is_file():
            raise SystemExit('missing minimal static SDL3 archive for %s: %s\n'
                             'hint: run `python scripts/build_sdl3.py --arch=%s`' %
                             (arch, sdl3_lib, arch))
        opts += [
            '-Ducrt_libdir=%s' % (tc / 'lib').as_posix(),
            '-Dsdl3_incdir=%s' % sdl3_inc.as_posix(),
            '-Dsdl3_lib=%s' % sdl3_lib.as_posix(),
        ]
        if arch == 'x64':
            cairo_x64 = DEPS / 'cairo-1.18.0/build-nofont/src/libcairo.a'
            opts += ['-Dcairo_lib=%s' % cairo_x64.as_posix()]
        if arch == 'arm64':
            cairo_arm64 = DEPS / 'cairo-1.18.0/build-nofont-arm64/src/libcairo.a'
            if not cairo_arm64.is_file():
                raise SystemExit('missing ARM64 Cairo archive: %s' % cairo_arm64)
            opts += ['-Dcairo_lib=%s' % cairo_arm64.as_posix()]
        if arch == 'x86':
            cairo_x86 = X86_PREFIX / 'lib/libcairo.a'
            if not cairo_x86.is_file():
                raise SystemExit('missing 32-bit Cairo archive: %s' % cairo_x86)
            opts += [
                '-Dextra_libdir=%s' % (X86_PREFIX / 'lib').as_posix(),
                '-Dcairo_lib=%s' % cairo_x86.as_posix(),
            ]
        native_name = 'native' + ('-' + arch if arch != 'x64' else '') + ('-lto' if use_lto else '') + '.ini'
        native = ART / native_name
        bin_lines = [
            "cmake = '%s'" % (tc / 'bin' / 'cmake.exe').as_posix(),
        ]
        c_link_args = []
        if use_lto:
            clang_c = tc / 'bin' / 'clang.exe'
            clang_cpp = tc / 'bin' / 'clang++.exe'
            llvm_ar = tc / 'bin' / 'llvm-ar.exe'
            if not clang_c.is_file() or not llvm_ar.is_file():
                raise SystemExit('--lto requires clang.exe and llvm-ar.exe in %s' % (tc / 'bin'))
            bin_lines += [
                "c = '%s'" % clang_c.as_posix(),
                "cpp = '%s'" % clang_cpp.as_posix(),
                "ar = '%s'" % llvm_ar.as_posix(),
                "c_ld = 'lld'",
                "cpp_ld = 'lld'",
            ]
            c_link_args = ['-Wl,--icf=safe']
        else:
            cc_c = _detect_c_compiler(tc, arch)
            if cc_c.name != 'gcc.exe':
                bin_lines.append("c = '%s'" % cc_c.as_posix())
                cpp_name = 'clang++.exe' if cc_c.name.startswith('clang') else 'g++.exe'
                cpp_c = tc / 'bin' / cpp_name
                if cpp_c.is_file():
                    bin_lines.append("cpp = '%s'" % cpp_c.as_posix())
                ar_c = _tc_tool(tc, 'ar.exe')
                if ar_c.is_file():
                    bin_lines.append("ar = '%s'" % ar_c.as_posix())
                wr_c = _tc_tool(tc, 'windres.exe')
                if wr_c.is_file():
                    bin_lines.append("windres = '%s'" % wr_c.as_posix())
        native.write_text(
            '# generated by scripts/build.py -- do not edit\n'
            '[binaries]\n'
            + '\n'.join(bin_lines) + '\n\n'
            '[built-in options]\n'
            'c_args = []\n'
            'c_link_args = %r\n' % c_link_args,
            encoding='utf-8')
        opts += ['--native-file', str(native)]
        meson_exe = str(tc / 'bin/meson.exe')
        ninja_exe = str(tc / 'bin/ninja.exe')
    else:
        if semi_static:
            sdl3_prefix = DEPS / ('sdl3-linux-' + arch)
            sdl3_inc = sdl3_prefix / 'include'
            sdl3_lib = sdl3_prefix / 'lib/libSDL3.a'
            if not sdl3_lib.is_file():
                raise SystemExit('missing minimal static Linux SDL3 archive: %s\n'
                                 'hint: run `python3 scripts/build_sdl3.py --arch=%s`' % (sdl3_lib, arch))
            opts += [
                '-Dlinux_semi_static=true',
                '-Dsdl3_incdir=%s' % sdl3_inc.as_posix(),
                '-Dsdl3_lib=%s' % sdl3_lib.as_posix(),
            ]
        meson_exe = shutil.which('meson') or 'meson'
        ninja_exe = shutil.which('ninja') or 'ninja'

    if (build / 'build.ninja').is_file():
        cmd = [meson_exe, 'setup', '--wipe', str(build), str(STAGE)] + opts
    else:
        rmtree(build)
        cmd = [meson_exe, 'setup', str(build), str(STAGE)] + opts
    suffix = ('' if IS_WIN else '-' + HOST_OS) + ('-' + arch if arch != 'x64' else '')
    log = ART / ('setup-%s%s.log' % (target, suffix))
    r = subprocess.run([str(c) for c in cmd], env=env,
                       capture_output=True, text=True,
                       encoding='utf-8', errors='replace')
    log.write_text((r.stdout or '') + (r.stderr or ''), encoding='utf-8')
    if r.returncode != 0:
        raise SystemExit('meson setup FAILED, tail of %s:\n%s' %
                         (log, '\n'.join((r.stderr or r.stdout).splitlines()[-35:])))
    print('    log: build/%s' % log.name)

    print('== [3/6] ninja ==')
    log = ART / ('build-%s%s.log' % (target, suffix))
    jobs = str(max(2, min(8, os.cpu_count() or 4)))
    ninja_targets = ['src/lite/' + exe_name]
    if target == 'offline':
        ninja_targets.append('src/lite/libnorthstar-gui-headless.a')
    r = subprocess.run([ninja_exe, '-C', str(build), '-j' + jobs] + ninja_targets,
                       env=env, capture_output=True, text=True,
                       encoding='utf-8', errors='replace')
    log.write_text((r.stdout or '') + (r.stderr or ''), encoding='utf-8')
    if r.returncode != 0:
        raise SystemExit('ninja FAILED, tail of %s:\n%s' %
                         (log, '\n'.join((r.stderr or r.stdout).splitlines()[-40:])))
    exe = build / 'src/lite' / exe_name
    size = exe.stat().st_size
    print('    exe: %s (%d bytes / %.2f MiB)' % (exe, size, size / (1024.0 * 1024.0)))
    print('    log: build/%s' % log.name)
    return exe


SYSTEM_DLL = re.compile(
    r'^(advapi32|bcrypt|comdlg32|gdi32|imm32|kernel32|msvcrt|ole32|oleaut32|setupapi|shell32|user32|'
    r'version|ws2_32|msimg32|winmm|api-ms-win-|ext-ms-)', re.I)

LINUX_ALLOWED_SO = re.compile(
    r'^(libc|libm|libpthread|libdl|librt|libgcc_s|libstdc\+\+|libatomic|ld-linux|'
    r'libglib-2\.0|libgobject-2\.0|libgio-2\.0|libgmodule-2\.0|'
    r'libcairo|libpixman-1|libpng16|libz|libpcre2-8|libffi|'
    r'libfontconfig|libfreetype|libharfbuzz|libfribidi|libthai|libgraphite2|libexpat|libbz2|'
    r'libSDL3|libseccomp|libbrotli|libzstd|libdbus-1|libwayland-|libxkbcommon|libX11|libXext)', re.I)


def gate_deps(exe, offline, arch='x64', semi_static=False):
    print('== [4/6] gate: dependency closure (%s/%s%s) ==' % (
        HOST_OS, arch, '/semi-static' if semi_static else ''))
    if IS_WIN:
        tc = toolchain_root(arch)
        out = run([_tc_tool(tc, 'objdump.exe'), '-p', exe], env=win_env(arch)).stdout
        dlls = [m.group(1).strip() for m in
                re.finditer(r'DLL Name:\s*(\S+)', out)]
        third = sorted({d for d in dlls if not SYSTEM_DLL.match(d)})
        if offline and third:
            raise SystemExit('THIRD-PARTY DLL IMPORTED: %s' % ', '.join(third))
        m_sub = re.search(r'Subsystem\s*:?\s*(?:0x)?([0-9a-fA-F]+)', out)
        sub = m_sub.group(1) if m_sub else 'unknown'
        sub_is_gui = sub != 'unknown' and int(sub, 16) == 2
        if offline and not sub_is_gui:
            raise SystemExit('UNEXPECTED PE SUBSYSTEM: %s (expected 00000002 Windows GUI)' % sub)
        print('    %s (PE Subsystem: %08x Windows GUI)' % (
            '0 third-party DLL: OK' if offline
            else '(lite target: third-party DLLs expected)',
            int(sub, 16) if sub != 'unknown' else 0))
    elif HOST_OS == 'darwin':
        otool = shutil.which('otool') or 'otool'
        out = run([otool, '-L', exe]).stdout
        libs = []
        for line in out.splitlines()[1:]:
            line = line.strip()
            if not line:
                continue
            libs.append(line.split(' (', 1)[0])
        allowed_prefixes = ('/System/Library/', '/usr/lib/', '/opt/homebrew/', '/usr/local/', '@rpath/', '@loader_path/')
        bad = [s for s in libs if not s.startswith(allowed_prefixes)]
        if offline and bad:
            raise SystemExit('UNEXPECTED MACOS DYLIB: %s' % ', '.join(bad))
        print('    %d dylibs OK (macOS otool verified): %s' % (len(libs), ', '.join(libs[:8]) + (' ...' if len(libs) > 8 else '')))
    else:
        readelf = shutil.which('readelf') or 'readelf'
        ldd = shutil.which('ldd') or 'ldd'
        out = run([readelf, '-d', exe]).stdout
        needed = [m.group(1).strip() for m in
                  re.finditer(r'\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]', out)]
        bad = sorted({s for s in needed if not LINUX_ALLOWED_SO.match(s)})
        if offline and bad:
            raise SystemExit('UNEXPECTED SHARED LIBRARY: %s' % ', '.join(bad))
        if semi_static:
            forbidden = {'libSDL3.so.0', 'libseccomp.so.2', 'libfribidi.so.0', 'libthai.so.0'}
            leaked = sorted(set(needed) & forbidden)
            if leaked:
                raise SystemExit('SEMI-STATIC LEAKED SHARED LIB(S): %s' % ', '.join(leaked))
        ldd_out = run([ldd, exe]).stdout
        if 'not found' in ldd_out:
            raise SystemExit('MISSING RUNTIME LIBRARY:\n%s' % ldd_out)
        print('    %d DT_NEEDED libs OK (%s, no missing): %s' %
              (len(needed), 'semi-static verified' if semi_static else 'all whitelisted',
               ', '.join(needed)))


def _paeth_predictor(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _decode_png_rgb(path):
    """Pure-stdlib 8-bit non-interlaced RGB/RGBA PNG decoder for verify gates."""
    raw = Path(path).read_bytes()
    if len(raw) < 33 or raw[:8] != b'\x89PNG\r\n\x1a\n':
        raise SystemExit('invalid PNG signature: %s' % path)
    pos = 8
    w = h = bit_depth = color_type = comp = filt = interlace = None
    idat = bytearray()
    try:
        while pos + 8 <= len(raw):
            length, ctype = struct.unpack('>I4s', raw[pos:pos + 8])
            pos += 8
            if pos + length + 4 > len(raw):
                raise SystemExit('truncated PNG chunk %r in %s' % (ctype, path))
            cdata = raw[pos:pos + length]
            pos += length + 4  # skip CRC
            if ctype == b'IHDR':
                if length != 13:
                    raise SystemExit('invalid IHDR length %d in %s' % (length, path))
                w, h, bit_depth, color_type, comp, filt, interlace = struct.unpack('>IIBBBBB', cdata)
            elif ctype == b'IDAT':
                idat.extend(cdata)
            elif ctype == b'IEND':
                break
        if (w is None or h is None or w <= 0 or h <= 0 or
                bit_depth != 8 or comp != 0 or filt != 0 or
                interlace != 0 or color_type not in (2, 6)):
            raise SystemExit('unsupported PNG format (%s): %sx%s depth=%s type=%s comp=%s filt=%s interlace=%s' %
                             (path, w, h, bit_depth, color_type, comp, filt, interlace))
        bpp = 4 if color_type == 6 else 3
        stride = w * bpp
        decomp = zlib.decompress(bytes(idat))
    except (struct.error, zlib.error) as exc:
        raise SystemExit('corrupt PNG %s: %s' % (path, exc))
    if len(decomp) < h * (1 + stride):
        raise SystemExit('truncated PNG IDAT: %s' % path)

    prev = bytearray(stride)
    rgb = bytearray(w * h * 3)
    off = 0
    for y in range(h):
        ftype = decomp[off]
        off += 1
        row = bytearray(decomp[off:off + stride])
        off += stride
        if ftype == 0:
            pass
        elif ftype == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                ul = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth_predictor(left, up, ul)) & 0xFF
        else:
            raise SystemExit('unsupported PNG filter %d in %s' % (ftype, path))
        prev = row
        dst = y * w * 3
        if bpp == 3:
            rgb[dst:dst + w * 3] = row
        else:
            rgb[dst:dst + w * 3:3] = row[0::4]
            rgb[dst + 1:dst + w * 3:3] = row[1::4]
            rgb[dst + 2:dst + w * 3:3] = row[2::4]
    return w, h, rgb


def _scan_cleartype_band(rgb, w, y0, y1):
    max_rb = 0
    max_br = 0
    subpx_cnt = 0
    bright_cnt = 0
    for y in range(y0, y1):
        row_off = y * w * 3
        for x in range(w):
            i = row_off + x * 3
            rv = rgb[i]
            gv = rgb[i + 1]
            bv = rgb[i + 2]
            if rv > 120 or gv > 120 or bv > 120:
                bright_cnt += 1
            d_rb = rv - bv
            if d_rb > max_rb:
                max_rb = d_rb
            if -d_rb > max_br:
                max_br = -d_rb
            if d_rb >= 20 or d_rb <= -20:
                subpx_cnt += 1
    return bright_cnt, max_rb, max_br, subpx_cnt


def gate_cleartype_multiscale(exe, shot, env, arch):
    """Render neutral white text on neutral dark background across 5 DPI scales
    and independently verify both:
      - top half: plain container (20px + 12px)
      - bottom half: rounded overflow:hidden card (12px + 14px small text only)
    guaranteeing real RGB ClearType subpixel antialiasing + exact dimensions."""
    ct_html = shot / 'cleartype_multiscale.html'
    ct_html.write_text(
        '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><style>'
        '*{box-sizing:border-box}'
        'body{margin:0;padding:10px 14px;background:#141414;color:#f0f0f0;'
        'font-family:"Microsoft YaHei UI","Microsoft YaHei",sans-serif}'
        '.plain{height:94px;padding:10px 14px;margin-bottom:12px;background:#1c1c1c;'
        'border:1px solid #383838}'
        '.card{height:94px;padding:10px 14px;background:#1c1c1c;'
        'border:1px solid #383838;border-radius:8px;overflow:hidden}'
        '.t1{font-size:12px;line-height:1.5}'
        '.t2{font-size:14px;font-weight:700;line-height:1.5}'
        '.t3{font-size:20px;font-weight:700;line-height:1.4}'
        '</style></head><body>'
        '<div class="plain">'
        '<div class="t3">Northstar GUI · 清晰度自动门禁 1024x768</div>'
        '<div class="t1">点击按钮进入示例页面 1区 示例区服 278ms ABCDEFG 0123456789</div>'
        '</div>'
        '<div class="card">'
        '<div class="t2">圆角裁剪容器 overflow:hidden ClearType 小字号回归校验</div>'
        '<div class="t1">启动器与配置器多倍率 DPI 像素级验证（0.75x ~ 1.50x）微端预载正常</div>'
        '</div>'
        '</body></html>',
        encoding='utf-8')

    scales = (0.75, 0.89, 1.00, 1.25, 1.50)
    css_w, css_h = 640, 220
    summary = []
    for s in scales:
        ew = int(round(css_w * s))
        eh = int(round(css_h * s))
        tag = '%03d' % int(round(s * 100))
        out_png = shot / ('ct_%s.png' % tag)
        if out_png.exists():
            out_png.unlink()
        r = subprocess.run(
            [str(exe),
             '--size=%dx%d' % (ew, eh),
             '--scale=%.2f' % s,
             '--shot=' + str(out_png),
             '--shot-ms=500',
             str(ct_html)],
            cwd=shot, env=env, capture_output=True, text=True,
            encoding='utf-8', errors='replace', timeout=25)
        if r.returncode != 0 or not out_png.is_file() or out_png.stat().st_size == 0:
            raise SystemExit('ClearType gate render FAILED at %.2fx (%s): exit=%s\n%s' %
                             (s, arch, r.returncode, r.stderr))
        w, h, rgb = _decode_png_rgb(out_png)
        if abs(w - ew) > 1 or abs(h - eh) > 1:
            raise SystemExit('ClearType gate size mismatch at %.2fx (%s): got %dx%d, want %dx%d' %
                             (s, arch, w, h, ew, eh))
        mid = h // 2
        for band_name, y0, y1 in (('plain', 0, mid), ('rounded-clip', mid, h)):
            bright_cnt, max_rb, max_br, subpx_cnt = _scan_cleartype_band(rgb, w, y0, y1)
            if bright_cnt < 250:
                raise SystemExit('ClearType gate blank %s band at %.2fx (%s): bright=%d' %
                                 (band_name, s, arch, bright_cnt))
            if IS_WIN and (max_rb < 80 or max_br < 80 or subpx_cnt < 100):
                raise SystemExit(
                    'ClearType gate FAILED (%s) at %.2fx (%s): RGB subpixel signature missing '
                    '(max_RB=%d, max_BR=%d, subpx=%d)' %
                    (band_name, s, arch, max_rb, max_br, subpx_cnt))
        summary.append('%.2fx(RB=%d,BR=%d)' % (s, max_rb, max_br))
    print('    %s 5-scale gate (plain + rounded-clip): OK [%s]' %
          ('ClearType' if IS_WIN else 'Text AA', ', '.join(summary)))


def gate_render(exe, target, expect_md5, arch='x64'):
    offline = target == 'offline'
    print('== [5/6] gate: %s + deterministic render + UTF-8/JS/anti-hang (%s/%s) ==' %
          ('minimal PATH' if (offline and IS_WIN) else 'offscreen' if not IS_WIN else 'full PATH',
           HOST_OS, arch))
    index = FIXTURE_INDEX
    if not index.is_file():
        raise SystemExit('missing %s' % index)
    shot = ART / ('verify-' + target + ('' if IS_WIN else '-' + HOST_OS) + ('-' + arch if arch != 'x64' else ''))
    shot.mkdir(parents=True, exist_ok=True)
    env = win_env(arch)
    if offline and IS_WIN:
        env['PATH'] = r'C:\Windows\System32;C:\Windows'
    if not IS_WIN:
        # Homebrew SDL3's `offscreen` driver on macOS tries to load EGL/GLES;
        # `dummy` provides a pure software framebuffer with zero GL dependency.
        default_drv = 'dummy' if HOST_OS == 'darwin' else 'offscreen'
        env['SDL_VIDEODRIVER'] = os.environ.get('NS_TEST_VIDEODRIVER', default_drv)
    env['NS_GUI_TRACE'] = '1'

    # Generate a Chinese-path + JS dynamic DOM + window.host regression fixture.
    cn_dir = shot / '中文用例'
    cn_dir.mkdir(parents=True, exist_ok=True)
    cn_html = cn_dir / '测试页.html'
    cn_html.write_text(
        '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">'
        '<title>中文动态渲染校验</title><style>'
        'body{margin:24px;background:#121824;color:#f0f4f8;font-family:"Microsoft YaHei",sans-serif}'
        '#box{padding:16px;border:1px solid #4dabf7;border-radius:8px;font-size:20px;margin-bottom:12px}'
        '#host-info{padding:12px 16px;border:1px solid #69db7c;border-radius:8px;color:#69db7c;font-size:16px}'
        '</style></head><body><div id="box">INIT</div><div id="host-info">WAIT</div>'
        '<script>'
        'document.getElementById("box").textContent="中文路径与JS动态渲染通过";'
        'function probe(){if(window.host&&window.host.call){'
        'window.host.call("info").then(function(d){'
        'document.getElementById("host-info").textContent="HOST:"+d.version+" ("+d.platform+")";});}}'
        'if(window.host&&window.host.call)probe();else window.addEventListener("hostready",probe);'
        '</script></body></html>',
        encoding='utf-8')
    cn_png = cn_dir / '测试输出.png'
    if cn_png.exists():
        cn_png.unlink()

    cases = [
        (shot / 'a.png', str(index), 4000),
        (shot / 'b.png', str(index), 4000),
        (shot / 'c.png', 'data:text/html,<h1>ok</h1>', 1200),
        (shot / 'd.png', 'about:blank', 1200),
        (cn_png, str(cn_html), 1200),
    ]
    for out_png, url, ms in cases:
        if out_png.exists():
            out_png.unlink()
        r = subprocess.run([str(exe), '--scale=1.00', '--shot=' + str(out_png),
                            '--shot-ms=%d' % ms, url],
                           cwd=shot, env=env, capture_output=True, text=True,
                           encoding='utf-8', errors='replace', timeout=30)
        if r.returncode != 0 or not out_png.is_file() or out_png.stat().st_size == 0:
            raise SystemExit('render FAILED for %s: exit=%s\n%s' %
                             (out_png.name, r.returncode, r.stderr))

    # Anti-hang regression gate: --shot= on a missing file must exit non-zero fast.
    miss_png = shot / 'should_not_exist.png'
    if miss_png.exists():
        miss_png.unlink()
    try:
        r_miss = subprocess.run(
            [str(exe), '--shot=' + str(miss_png), '--shot-ms=2000',
             str(shot / 'definitely_missing_404.html')],
            cwd=shot, env=env, capture_output=True, text=True,
            encoding='utf-8', errors='replace', timeout=5)
    except subprocess.TimeoutExpired:
        raise SystemExit('anti-hang FAILED: --shot hung on missing file')
    if r_miss.returncode == 0 or miss_png.exists():
        raise SystemExit('anti-hang FAILED: expected non-zero exit (got %d)' %
                         r_miss.returncode)
    print('    UTF-8/JS render: OK (%s, %d bytes)' % (cn_png.name, cn_png.stat().st_size))
    print('    --shot anti-hang: OK (missing file exited %d quickly)' % r_miss.returncode)

    gate_cleartype_multiscale(exe, shot, env, arch)

    # Headless interactive window / scrollbar / engine lifecycle smoke test.
    st_png = shot / 'selftest.png'
    if st_png.exists():
        st_png.unlink()
    try:
        r_st = subprocess.run(
            [str(exe), '--selftest', '--scale=1.00', '--shot=' + str(st_png), str(index)],
            cwd=shot, env=env, capture_output=True, text=True,
            encoding='utf-8', errors='replace', timeout=20)
    except subprocess.TimeoutExpired:
        raise SystemExit('--selftest FAILED: timed out (%s)' % arch)
    if r_st.returncode != 0 or not st_png.is_file() or st_png.stat().st_size == 0:
        raise SystemExit('--selftest FAILED (%s): exit=%d\n%s' %
                         (arch, r_st.returncode, r_st.stderr or r_st.stdout))
    if '[selftest] scroll=(' not in (r_st.stdout or ''):
        raise SystemExit('--selftest FAILED (%s): missing scroll report\n%s' %
                         (arch, r_st.stdout))
    print('    --selftest lifecycle: OK (headless, %d bytes)' % st_png.stat().st_size)

    # Interactive input / IME caret tracking / Tab focus / Enter / window.host
    # bidirectional bridge (call + emit/on) end-to-end headless gate.
    inter_html = shot / 'interactive_gate.html'
    inter_html.write_text(
        '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">'
        '<title>INIT</title><style>'
        '*{box-sizing:border-box}'
        'body{margin:0;padding:24px;background:#141414;color:#f0f0f0;'
        'font-family:"Microsoft YaHei UI","Microsoft YaHei",sans-serif}'
        'input{display:block;width:360px;height:36px;padding:6px 10px;'
        'margin-bottom:24px;font-size:15px;background:#1f2430;color:#fff;'
        'border:1px solid #3a455a;border-radius:6px}'
        '</style></head><body>'
        '<input id="in1" type="text">'
        '<input id="in2" type="text">'
        '<div id="log">WAIT</div>'
        '<script>'
        'var in1=document.getElementById("in1"),in2=document.getElementById("in2");'
        'var enterOk=false,infoOk=false,pingTag="";'
        'function check(){'
        '  var v1=in1.value,v2=in2.value;'
        '  if(v1==="ab测试"&&v2==="第二框"&&enterOk&&infoOk&&pingTag==="sdl3"){'
        '    document.title="PASS:in1="+v1+"|in2="+v2+"|ping="+pingTag;'
        '  }else{'
        '    document.title="PENDING:v1="+v1+"|v2="+v2+"|e="+enterOk+"|i="+infoOk+"|p="+pingTag;'
        '  }'
        '}'
        'in1.addEventListener("input",check);'
        'in2.addEventListener("input",check);'
        'in2.addEventListener("keydown",function(e){if(e.key==="Enter"){enterOk=true;check();}});'
        'function initHost(){'
        '  if(!window.host||!window.host.call)return;'
        '  window.host.on("st_ping",function(d){if(d&&d.ok&&d.tag){pingTag=d.tag;check();}});'
        '  window.host.call("info").then(function(d){if(d&&d.version&&d.platform){infoOk=true;check();}});'
        '}'
        'if(window.host&&window.host.call)initHost();'
        'else window.addEventListener("hostready",initHost);'
        '</script></body></html>',
        encoding='utf-8')
    inter_png = shot / 'interactive_gate.png'
    if inter_png.exists():
        inter_png.unlink()
    try:
        r_in = subprocess.run(
            [str(exe), '--selftest-interactive',
             '--size=640x320', '--scale=1.00',
             '--shot=' + str(inter_png), str(inter_html)],
            cwd=shot, env=env, capture_output=True, text=True,
            encoding='utf-8', errors='replace', timeout=20)
    except subprocess.TimeoutExpired:
        raise SystemExit('--selftest-interactive FAILED: timed out (%s)' % arch)
    if (r_in.returncode != 0 or 'title=PASS:' not in (r_in.stdout or '') or
            not inter_png.is_file() or inter_png.stat().st_size == 0):
        raise SystemExit('--selftest-interactive FAILED (%s): exit=%d\nstdout:\n%s\nstderr:\n%s' %
                         (arch, r_in.returncode, r_in.stdout, r_in.stderr))
    print('    --selftest-interactive (input+IME-caret+host-bridge): OK')

    ma, mb = md5(shot / 'a.png'), md5(shot / 'b.png')
    print('    a.png md5 = %s' % ma)
    print('    b.png md5 = %s' % mb)
    if ma != mb:
        raise SystemExit('render not deterministic')
    if target == 'offline' and expect_md5:
        if ma != expect_md5:
            raise SystemExit('BASELINE MISMATCH: expected %s (got %s)\n'
                             '(an intentional render change must pass --expect-md5 '
                             'or update build.py:EXPECT_MD5)' % (expect_md5, ma))
        print('    baseline md5: OK')
    return ma


def deliver(exe, expected_md5):
    print('== [6/6] deliver ==')
    DIST.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe, DIST / 'northstar-gui.exe')
    shutil.copy2(FIXTURE_INDEX, DIST / 'index.html')
    env = win_env()
    env['PATH'] = r'C:\Windows\System32;C:\Windows'
    probe = DIST / '_selfcheck.png'
    if probe.exists():
        probe.unlink()
    r = subprocess.run([str(DIST / 'northstar-gui.exe'),
                        '--scale=1.00', '--shot=' + str(probe), 'index.html'],
                       cwd=DIST, env=env, capture_output=True, timeout=30)
    if r.returncode != 0 or not probe.exists():
        raise SystemExit('delivery self-check failed to run')
    got = md5(probe)
    probe.unlink()
    if got != expected_md5:
        raise SystemExit('delivery self-check FAILED (%s)' % got)
    print('    dist updated, self-check md5 OK')



def _project_version():
    vf = ROOT / 'VERSION'
    if vf.is_file():
        v = vf.read_text(encoding='utf-8').strip()
        if v:
            return v[1:] if (v.startswith('v') and len(v) > 1 and v[1].isdigit()) else v
    return '1.2.0'


def _verify_sdk_header_version(header_h, expected_ver):
    txt = Path(header_h).read_text(encoding='utf-8')
    m_maj = re.search(r'#define\s+NS_GUI_SDK_VERSION_MAJOR\s+(\d+)', txt)
    m_min = re.search(r'#define\s+NS_GUI_SDK_VERSION_MINOR\s+(\d+)', txt)
    m_pat = re.search(r'#define\s+NS_GUI_SDK_VERSION_PATCH\s+(\d+)', txt)
    if m_maj and m_min and m_pat:
        hdr_ver = '%s.%s.%s' % (m_maj.group(1), m_min.group(1), m_pat.group(1))
        if hdr_ver != expected_ver:
            raise SystemExit('VERSION mismatch: VERSION file is %s, but %s defines %s' %
                             (expected_ver, Path(header_h).name, hdr_ver))


def _write_sdk_package_files(sdk_dir, lib_subdir, has_headless, is_win, semi_static=False):
    sdk_dir = Path(sdk_dir)
    pc_dir = sdk_dir / 'lib' / lib_subdir / 'pkgconfig'
    cmake_dir = sdk_dir / 'cmake' / 'NorthstarGui'
    pc_dir.mkdir(parents=True, exist_ok=True)
    cmake_dir.mkdir(parents=True, exist_ok=True)
    sdk_ver = _project_version()
    _verify_sdk_header_version(sdk_dir / 'include' / 'northstar_gui_sdk.h', sdk_ver)

    if is_win:
        sdk_libs = ('-lgdi32 -lwinmm -lshell32 -lole32 -loleaut32 -luuid -limm32 '
                    '-lversion -lsetupapi -lbcrypt -ladvapi32 -luser32 -lws2_32 -lmsimg32 -lm')
        hl_libs = ('-lgdi32 -lole32 -loleaut32 -luuid -ladvapi32 -luser32 '
                   '-lws2_32 -lmsimg32 -lshell32 -lbcrypt -lm')
        posix_reqs = ''
        posix_link = ''
    elif HOST_OS == 'darwin':
        base_reqs = 'glib-2.0 gobject-2.0 gio-2.0 cairo harfbuzz fontconfig freetype2 fribidi zlib'
        posix_reqs = base_reqs + ' sdl3'
        posix_link = '-lpthread -lm -lc++'
    else:
        base_reqs = 'glib-2.0 gobject-2.0 gio-2.0 cairo harfbuzz fontconfig freetype2 zlib'
        posix_reqs = base_reqs + ('' if semi_static else ' sdl3 libseccomp fribidi')
        posix_link = '-ldl -lpthread -lm -lstdc++'

    (pc_dir / 'northstar-gui-sdk.pc').write_text(
        'prefix=${pcfiledir}/../../..\n'
        'libdir=${prefix}/lib/' + lib_subdir + '\n'
        'includedir=${prefix}/include\n\n'
        'Name: northstar-gui-sdk\n'
        'Description: Northstar GUI embedded HTML/CSS/JS desktop SDK (static)\n'
        'Version: ' + sdk_ver + '\n'
        + ('' if is_win else ('Requires: ' + posix_reqs + '\n'))
        + 'Cflags: -I${includedir}\n'
        'Libs: ' + (('-L${libdir} -lnorthstar_gui_sdk ' + sdk_libs)
                    if is_win else ('${libdir}/libnorthstar_gui_sdk.a ' + posix_link)) + '\n',
        encoding='utf-8',
    )
    if has_headless:
        (pc_dir / 'northstar-gui-headless.pc').write_text(
            'prefix=${pcfiledir}/../../..\n'
            'libdir=${prefix}/lib/' + lib_subdir + '\n'
            'includedir=${prefix}/include\n\n'
            'Name: northstar-gui-headless\n'
            'Description: Northstar GUI zero-SDL3 offscreen HTML/CSS/JS SDK (static)\n'
            'Version: ' + sdk_ver + '\n'
            + ('' if is_win else ('Requires: ' + base_reqs + '\n'))
            + 'Cflags: -I${includedir}\n'
            'Libs: ' + (('-L${libdir} -lnorthstar_gui_headless ' + hl_libs)
                        if is_win else ('${libdir}/libnorthstar_gui_headless.a ' + posix_link)) + '\n',
            encoding='utf-8',
        )
    if not is_win:
        (pc_dir / 'northstar-gui-sdk-shared.pc').write_text(
            'prefix=${pcfiledir}/../../..\n'
            'libdir=${prefix}/lib/' + lib_subdir + '\n'
            'includedir=${prefix}/include\n\n'
            'Name: northstar-gui-sdk-shared\n'
            'Description: Northstar GUI embedded HTML/CSS/JS desktop SDK (shared)\n'
            'Version: ' + sdk_ver + '\n'
            'Requires: ' + posix_reqs + '\n'
            'Cflags: -I${includedir}\n'
            'Libs: -L${libdir} -lnorthstar_gui_sdk -Wl,-rpath,${libdir} ' + posix_link + '\n',
            encoding='utf-8',
        )
        if has_headless:
            (pc_dir / 'northstar-gui-headless-shared.pc').write_text(
                'prefix=${pcfiledir}/../../..\n'
                'libdir=${prefix}/lib/' + lib_subdir + '\n'
                'includedir=${prefix}/include\n\n'
                'Name: northstar-gui-headless-shared\n'
                'Description: Northstar GUI zero-SDL3 offscreen HTML/CSS/JS SDK (shared)\n'
                'Version: ' + sdk_ver + '\n'
                'Requires: ' + base_reqs + '\n'
                'Cflags: -I${includedir}\n'
                'Libs: -L${libdir} -lnorthstar_gui_headless -Wl,-rpath,${libdir} ' + posix_link + '\n',
                encoding='utf-8',
            )

    cmake_text = (
        '# Generated by scripts/build.py --export-sdk\n'
        'get_filename_component(_NS_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)\n'
        'if(NOT TARGET NorthstarGui::sdk)\n'
        '  add_library(NorthstarGui::sdk STATIC IMPORTED)\n'
        '  set_target_properties(NorthstarGui::sdk PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_sdk.a"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_headless.a" AND NOT TARGET NorthstarGui::headless)\n'
        '  add_library(NorthstarGui::headless STATIC IMPORTED)\n'
        '  set_target_properties(NorthstarGui::headless PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_headless.a"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/northstar_gui_sdk.lib" AND NOT TARGET NorthstarGui::sdk_shared)\n'
        '  add_library(NorthstarGui::sdk_shared SHARED IMPORTED)\n'
        '  set_target_properties(NorthstarGui::sdk_shared PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/northstar_gui_sdk.dll"\n'
        '    IMPORTED_IMPLIB "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/northstar_gui_sdk.lib"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '    INTERFACE_COMPILE_DEFINITIONS "NS_GUI_USE_SHARED"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/northstar_gui_headless.lib" AND NOT TARGET NorthstarGui::headless_shared)\n'
        '  add_library(NorthstarGui::headless_shared SHARED IMPORTED)\n'
        '  set_target_properties(NorthstarGui::headless_shared PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/northstar_gui_headless.dll"\n'
        '    IMPORTED_IMPLIB "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/northstar_gui_headless.lib"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '    INTERFACE_COMPILE_DEFINITIONS "NS_GUI_USE_SHARED"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_sdk.so" AND NOT TARGET NorthstarGui::sdk_shared)\n'
        '  add_library(NorthstarGui::sdk_shared SHARED IMPORTED)\n'
        '  set_target_properties(NorthstarGui::sdk_shared PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_sdk.so"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_headless.so" AND NOT TARGET NorthstarGui::headless_shared)\n'
        '  add_library(NorthstarGui::headless_shared SHARED IMPORTED)\n'
        '  set_target_properties(NorthstarGui::headless_shared PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_headless.so"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_sdk.dylib" AND NOT TARGET NorthstarGui::sdk_shared)\n'
        '  add_library(NorthstarGui::sdk_shared SHARED IMPORTED)\n'
        '  set_target_properties(NorthstarGui::sdk_shared PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_sdk.dylib"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '  )\n'
        'endif()\n'
        'if(EXISTS "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_headless.dylib" AND NOT TARGET NorthstarGui::headless_shared)\n'
        '  add_library(NorthstarGui::headless_shared SHARED IMPORTED)\n'
        '  set_target_properties(NorthstarGui::headless_shared PROPERTIES\n'
        '    IMPORTED_LOCATION "${_NS_SDK_ROOT}/lib/' + lib_subdir + '/libnorthstar_gui_headless.dylib"\n'
        '    INTERFACE_INCLUDE_DIRECTORIES "${_NS_SDK_ROOT}/include"\n'
        '  )\n'
        'endif()\n'
    )
    (cmake_dir / 'NorthstarGuiConfig.cmake').write_text(cmake_text, encoding='utf-8')


def _export_windows_dll(tc, arch, archive_a, header_h, sdk_lib, base_name, sys_libs):
    """Build a standalone Windows C-ABI DLL + .def + MSVC-compatible .lib import library."""
    hdr_text = Path(header_h).read_text(encoding='utf-8')
    syms = sorted(set(re.findall(r'NS_GUI_API\s+[^;(]*?\b(ns_gui_[a-z0-9_]+)\s*\(', hdr_text)))
    if not syms:
        raise SystemExit('no NS_GUI_API symbols found in %s' % header_h)

    dll_name = base_name + '.dll'
    dll_path = sdk_lib / dll_name
    def_path = sdk_lib / (base_name + '.def')
    lib_path = sdk_lib / (base_name + '.lib')

    def_path.write_text('LIBRARY ' + dll_name + '\nEXPORTS\n' +
                        '\n'.join('  ' + s for s in syms) + '\n', encoding='utf-8')

    cc = _detect_c_compiler(tc, arch)
    rt_flags = (['-Wl,-Bstatic', '-lwinpthread', '-lc++', '-Wl,-Bdynamic']
                if arch == 'arm64'
                else ['-static-libgcc', '-Wl,-Bstatic', '-lwinpthread', '-lstdc++', '-Wl,-Bdynamic'])
    cmd = [
        cc, '-shared', '-Os', '-o', dll_path,
        def_path, archive_a,
        *rt_flags,
        *sys_libs,
        '-Wl,--gc-sections', '-Wl,-s',
    ]
    run(cmd, env=win_env(arch))

    dlltool = _tc_tool(tc, 'dlltool.exe')
    run([dlltool, '-d', def_path, '-l', lib_path, '-D', dll_name], env=win_env(arch))
    # Verify exported DLL itself has zero third-party / MinGW runtime imports.
    imp_out = run([_tc_tool(tc, 'objdump.exe'), '-p', dll_path], env=win_env(arch)).stdout
    third = sorted({m.group(1).strip() for m in re.finditer(r'DLL Name:\s*(\S+)', imp_out)
                    if not SYSTEM_DLL.match(m.group(1).strip())})
    if third:
        raise SystemExit('THIRD-PARTY DLL IMPORTED BY %s: %s' % (dll_name, ', '.join(third)))
    print('    shared  : %s (%.2f MiB, %d exports, 0 third-party DLL) + %s' % (
        dll_path, dll_path.stat().st_size / (1024.0 * 1024.0), len(syms), lib_path.name))


def _export_posix_shared(archive_a, header_h, sdk_lib, base_name, pkg_reqs, extra_libs):
    """Build a standalone Linux (.so) or macOS (.dylib) C-ABI shared library
    exporting only the public NS_GUI_API symbols (for FFI / Python / Rust / Go)."""
    hdr_text = Path(header_h).read_text(encoding='utf-8')
    syms = sorted(set(re.findall(r'NS_GUI_API\s+[^;(]*?\b(ns_gui_[a-z0-9_]+)\s*\(', hdr_text)))
    if not syms:
        raise SystemExit('no NS_GUI_API symbols found in %s' % header_h)

    is_darwin = (HOST_OS == 'darwin')
    ext = '.dylib' if is_darwin else '.so'
    out_name = 'lib' + base_name + ext
    out_path = sdk_lib / out_name

    pkg_flags = []
    if pkg_reqs:
        r = run(['pkg-config', '--libs'] + list(pkg_reqs))
        pkg_flags = r.stdout.split()

    with tempfile.TemporaryDirectory(prefix='ns-shared-') as td:
        td_path = Path(td)
        if is_darwin:
            exp_file = td_path / (base_name + '.exp')
            exp_file.write_text('\n'.join('_' + s for s in syms) + '\n', encoding='utf-8')
            cxx = shutil.which('clang++') or shutil.which('c++') or 'clang++'
            undef_flags = []
            for s in syms:
                undef_flags += ['-Wl,-u,_' + s]
            cmd = [
                cxx, '-dynamiclib', '-Os',
                '-o', out_path,
                '-install_name', '@rpath/' + out_name,
                *undef_flags,
                '-Wl,-exported_symbols_list,' + str(exp_file),
                archive_a,
                *pkg_flags,
                *extra_libs,
            ]
        else:
            ver_map = td_path / (base_name + '.map')
            ver_map.write_text(
                '{\n  global:\n' + '\n'.join('    ' + s + ';' for s in syms) + '\n  local:\n    *;\n};\n',
                encoding='utf-8',
            )
            cxx = shutil.which('g++') or shutil.which('c++') or 'g++'
            undef_flags = ['-Wl,-u,' + s for s in syms]
            cmd = [
                cxx, '-shared', '-Os', '-fPIC',
                '-o', out_path,
                '-Wl,-soname,' + out_name,
                '-Wl,--version-script,' + str(ver_map),
                *undef_flags,
                archive_a,
                *pkg_flags,
                *extra_libs,
                '-Wl,--gc-sections', '-Wl,-s',
            ]
        run(cmd)

    print('    shared  : %s (%.2f MiB, %d exports)' % (
        out_path, out_path.stat().st_size / (1024.0 * 1024.0), len(syms)))


def _find_linux_static_extras():
    """Locate multiarch static archives for Linux semi-static bundling."""
    names = ('libseccomp.a', 'libfribidi.a', 'libthai.a', 'libdatrie.a')
    search_dirs = []
    for pkg in ('libseccomp', 'fribidi', 'libthai'):
        r = subprocess.run(['pkg-config', '--variable=libdir', pkg], capture_output=True, text=True)
        if r.returncode == 0 and r.stdout.strip():
            d = Path(r.stdout.strip())
            if d not in search_dirs:
                search_dirs.append(d)
    for d in sorted(Path('/usr/lib').glob('*-linux-gnu')):
        if d not in search_dirs:
            search_dirs.append(d)
    found = []
    for name in names:
        for d in search_dirs:
            p = d / name
            if p.is_file():
                found.append(p)
                break
    return found


def export_sdk_linux(build_dir, out_dir, arch='x64', semi_static=False):
    label = 'macOS' if HOST_OS == 'darwin' else 'Linux'
    print('== [SDK] export standalone %s SDK (%s, semi_static=%s) ==' % (label, arch, semi_static))
    out_dir = Path(out_dir).resolve()
    lib_subdir = ('darwin-' if HOST_OS == 'darwin' else 'linux-') + arch
    core_a = build_dir / 'src/lite/libnorthstar-gui-core.a'
    headless_a = build_dir / 'src/lite/libnorthstar-gui-headless.a'
    wtl_a = build_dir / 'src/web-text-lib/libweb-text-lib.a'
    wtl_cairo_a = build_dir / 'src/web-text-lib/libweb-text-lib-cairo.a'
    wtl_fc_a = build_dir / 'src/web-text-lib/libweb-text-lib-fc.a'
    lexbor_a = build_dir / 'subprojects/lexbor/liblexbor_static.a'
    quickjs_a = build_dir / 'subprojects/quickjs/libquickjs.a'
    wuffs_cands = list(build_dir.glob('subprojects/wuffs*/libwuffs.a'))
    plmpeg_a = build_dir / 'subprojects/plmpeg/libplmpeg.a'
    if not core_a.is_file() or not wuffs_cands:
        raise SystemExit('%s SDK export missing core/wuffs archive in %s' % (label, build_dir))

    base_libs = [core_a, wtl_a, wtl_cairo_a, wtl_fc_a, lexbor_a, quickjs_a, wuffs_cands[0]]
    if plmpeg_a.is_file():
        base_libs.append(plmpeg_a)
    extras = _find_linux_static_extras() if (semi_static and HOST_OS == 'linux') else []
    if semi_static and HOST_OS == 'linux':
        sdl3_a = DEPS / ('sdl3-linux-' + arch) / 'lib/libSDL3.a'
        if not sdl3_a.is_file():
            raise SystemExit('Linux semi-static SDK export missing %s' % sdl3_a)
        sdk_libs = list(base_libs) + [sdl3_a] + extras
    else:
        sdk_libs = list(base_libs)

    hl_libs = [headless_a if lib == core_a else lib for lib in base_libs] + extras

    sdk_inc = out_dir / 'include'
    sdk_lib = out_dir / 'lib' / lib_subdir
    sdk_inc.mkdir(parents=True, exist_ok=True)
    sdk_lib.mkdir(parents=True, exist_ok=True)
    for hdr in ('northstar_gui_sdk.h', 'northstar_gui_sdk.hpp', 'northstar_gui_headless.h'):
        shutil.copy2(OVERLAY / 'src/lite' / hdr, sdk_inc / hdr)

    ar_exe = shutil.which('ar') or 'ar'
    ranlib_exe = shutil.which('ranlib') or 'ranlib'
    strip_exe = shutil.which('strip')
    libtool_exe = shutil.which('libtool') if HOST_OS == 'darwin' else None

    def merge(target_a, items):
        if target_a.exists():
            target_a.unlink()
        existing = [str(Path(it)) for it in items if Path(it).is_file()]
        if HOST_OS == 'darwin' and libtool_exe:
            run([libtool_exe, '-static', '-o', str(target_a)] + existing)
            if strip_exe:
                run([strip_exe, '-S', target_a])
            return
        lines = ['CREATE %s' % target_a.as_posix()]
        for it in existing:
            lines.append('ADDLIB %s' % Path(it).as_posix())
        lines += ['SAVE', 'END', '']
        r = subprocess.run([ar_exe, '-M'], input='\n'.join(lines),
                           capture_output=True, text=True,
                           encoding='utf-8', errors='replace')
        if r.returncode != 0 or not target_a.is_file():
            raise SystemExit('ar -M FAILED:\n%s\n%s' % (r.stdout, r.stderr))
        if strip_exe:
            run([strip_exe, '--strip-debug', target_a])
        run([ranlib_exe, target_a])

    merged_a = sdk_lib / 'libnorthstar_gui_sdk.a'
    merge(merged_a, sdk_libs)
    has_hl = headless_a.is_file()
    if has_hl:
        hl_out = sdk_lib / 'libnorthstar_gui_headless.a'
        merge(hl_out, hl_libs)
        print('    headless: %s (%.2f MiB, zero SDL3)' % (hl_out, hl_out.stat().st_size / (1024.0 * 1024.0)))
    if HOST_OS == 'darwin':
        base_pkgs = ['glib-2.0', 'gobject-2.0', 'gio-2.0', 'cairo',
                     'harfbuzz', 'fontconfig', 'freetype2', 'fribidi', 'zlib']
        sdk_pkgs = base_pkgs + ['sdl3']
        extra_sys = ['-lpthread', '-lm']
    else:
        base_pkgs = ['glib-2.0', 'gobject-2.0', 'gio-2.0', 'cairo',
                     'harfbuzz', 'fontconfig', 'freetype2', 'zlib']
        sdk_pkgs = base_pkgs if semi_static else (base_pkgs + ['sdl3', 'libseccomp', 'fribidi'])
        extra_sys = ['-ldl', '-lpthread', '-lm']
    _export_posix_shared(merged_a, sdk_inc / 'northstar_gui_sdk.h', sdk_lib,
                         'northstar_gui_sdk', sdk_pkgs, extra_sys)
    if has_hl:
        _export_posix_shared(hl_out, sdk_inc / 'northstar_gui_headless.h', sdk_lib,
                             'northstar_gui_headless', base_pkgs, extra_sys)
    _write_sdk_package_files(out_dir, lib_subdir, has_hl, is_win=False, semi_static=semi_static)
    print('    archive : %s (%.2f MiB)' % (merged_a, merged_a.stat().st_size / (1024.0 * 1024.0)))
    print('    cmake   : %s' % (out_dir / 'cmake/NorthstarGui/NorthstarGuiConfig.cmake'))
    return out_dir


def export_sdk(build_dir, out_dir, arch='x64', semi_static=False, demo_dir=None):
    if not IS_WIN:
        return export_sdk_linux(build_dir, out_dir, arch=arch, semi_static=semi_static)
    """Bundle a single portable static library (out_dir/lib/<arch>/libnorthstar_gui_sdk.a)
    + headers + CMake/pkg-config files into `out_dir` (and optional starter demo into `demo_dir`)."""
    tc = toolchain_root(arch)
    print('== [SDK] export standalone SDK (%s) ==' % arch)
    out_dir = Path(out_dir).resolve()
    template_dir = ROOT / 'examples/sdk-demo'
    if demo_dir is not None and not template_dir.is_dir():
        raise SystemExit('missing SDK template directory: %s' % template_dir)

    core_a = build_dir / 'src/lite/libnorthstar-gui-core.a'
    dwrite_a = build_dir / 'libns-text-dwrite.a'
    lexbor_a = build_dir / 'subprojects/lexbor/liblexbor_static.a'
    quickjs_a = build_dir / 'subprojects/quickjs/libquickjs.a'
    wuffs_cands = list(build_dir.glob('subprojects/wuffs*/libwuffs.a'))
    intl_cands = list(build_dir.rglob('*libintl_stub*.obj'))
    if arch == 'x86':
        cairo_a = X86_PREFIX / 'lib/libcairo.a'
        gfx_lib = X86_PREFIX / 'lib'
        glib_lib = X86_PREFIX / 'lib' if (X86_PREFIX / 'lib/libglib-2.0.a').is_file() else (tc / 'lib')
    elif arch == 'arm64':
        cairo_a = DEPS / 'cairo-1.18.0/build-nofont-arm64/src/libcairo.a'
        gfx_lib = tc / 'lib'
        glib_lib = tc / 'lib'
    else:
        cairo_a = DEPS / 'cairo-1.18.0/build-nofont/src/libcairo.a'
        gfx_lib = tc / 'lib'
        glib_lib = tc / 'lib'

    if not core_a.is_file():
        raise SystemExit('SDK export missing %s (build --target=offline --arch=%s first)' % (core_a, arch))
    if not wuffs_cands:
        raise SystemExit('SDK export missing libwuffs.a in %s' % build_dir)
    if not intl_cands:
        raise SystemExit('SDK export missing libintl_stub.c.obj in %s' % build_dir)

    sdl3_a = DEPS / ('sdl3-' + arch) / 'lib/libSDL3.a'
    if not sdl3_a.is_file():
        raise SystemExit('SDK export missing minimal static SDL3 archive: %s\n'
                         'hint: run `python scripts/build_sdl3.py --arch=%s`' % (sdl3_a, arch))
    libs = [
        core_a,
        dwrite_a,
        sdl3_a,
        lexbor_a,
        quickjs_a,
        wuffs_cands[0],
        cairo_a,
        gfx_lib / 'libpixman-1.a',
        gfx_lib / 'libpng16.a',
        tc / 'lib/libz.a',
        glib_lib / 'libglib-2.0.a',
        glib_lib / 'libgobject-2.0.a',
        glib_lib / 'libgmodule-2.0.a',
        tc / 'lib/libpcre2-8.a',
        tc / 'lib/libffi.a',
    ]
    plmpeg_a = build_dir / 'subprojects/plmpeg/libplmpeg.a'
    if plmpeg_a.is_file():
        libs.append(plmpeg_a)
    for lib in libs:
        if not lib.is_file():
            raise SystemExit('SDK export missing archive: %s' % lib)

    sdk_inc = out_dir / 'include'
    sdk_lib = out_dir / 'lib' / arch
    for d in (sdk_inc, sdk_lib):
        d.mkdir(parents=True, exist_ok=True)
    legacy_flat = out_dir / 'lib/libnorthstar_gui_sdk.a'
    if legacy_flat.is_file():
        legacy_flat.unlink()

    shutil.copy2(OVERLAY / 'src/lite/northstar_gui_sdk.h',
                 sdk_inc / 'northstar_gui_sdk.h')
    shutil.copy2(OVERLAY / 'src/lite/northstar_gui_sdk.hpp',
                 sdk_inc / 'northstar_gui_sdk.hpp')
    shutil.copy2(OVERLAY / 'src/lite/northstar_gui_headless.h',
                 sdk_inc / 'northstar_gui_headless.h')

    merged_a = sdk_lib / 'libnorthstar_gui_sdk.a'
    if merged_a.exists():
        merged_a.unlink()

    mri_lines = ['CREATE %s' % merged_a.as_posix()]
    for lib in libs:
        mri_lines.append('ADDLIB %s' % lib.as_posix())
    mri_lines.append('ADDMOD %s' % intl_cands[0].as_posix())
    mri_lines += ['SAVE', 'END', '']
    mri_text = '\n'.join(mri_lines)

    ar_exe = _tc_tool(tc, 'ar.exe')
    r = subprocess.run([str(ar_exe), '-M'], input=mri_text, env=win_env(arch),
                       capture_output=True, text=True,
                       encoding='utf-8', errors='replace')
    if r.returncode != 0 or not merged_a.is_file():
        raise SystemExit('ar -M FAILED:\n%s\n%s' % (r.stdout, r.stderr))
    strip_exe = _tc_tool(tc, 'strip.exe')
    if strip_exe.is_file():
        run([strip_exe, '--strip-debug', merged_a], env=win_env(arch))
    run([_tc_tool(tc, 'ranlib.exe'), merged_a], env=win_env(arch))

    headless_a = build_dir / 'src/lite/libnorthstar-gui-headless.a'
    headless_out = sdk_lib / 'libnorthstar_gui_headless.a'
    if headless_a.is_file():
        hl_libs = [headless_a if lib == core_a else lib for lib in libs if lib != sdl3_a]
        if headless_out.exists():
            headless_out.unlink()
        hl_mri = ['CREATE %s' % headless_out.as_posix()]
        for lib in hl_libs:
            hl_mri.append('ADDLIB %s' % lib.as_posix())
        hl_mri.append('ADDMOD %s' % intl_cands[0].as_posix())
        hl_mri += ['SAVE', 'END', '']
        r2 = subprocess.run([str(ar_exe), '-M'], input='\n'.join(hl_mri), env=win_env(arch),
                            capture_output=True, text=True,
                            encoding='utf-8', errors='replace')
        if r2.returncode != 0 or not headless_out.is_file():
            raise SystemExit('ar -M (headless) FAILED:\n%s\n%s' % (r2.stdout, r2.stderr))
        if strip_exe.is_file():
            run([strip_exe, '--strip-debug', headless_out], env=win_env(arch))
        run([_tc_tool(tc, 'ranlib.exe'), headless_out], env=win_env(arch))
        print('    headless: %s (%.2f MiB, zero SDL3)' % (
            headless_out, headless_out.stat().st_size / (1024.0 * 1024.0)))

    if demo_dir is not None:
        demo_dir = Path(demo_dir).resolve()
        shutil.copytree(template_dir, demo_dir, dirs_exist_ok=True)
        bat = demo_dir / 'build.bat'
        if bat.is_file():
            bat.write_text(bat.read_text(encoding='utf-8'), encoding='utf-8', newline='\r\n')
        ico_src = UPSTREAM / 'data/icons/northstar.ico'
        if ico_src.is_file():
            assets_dir = demo_dir / 'assets'
            assets_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ico_src, assets_dir / 'app.ico')

    _export_windows_dll(
        tc, arch, merged_a, sdk_inc / 'northstar_gui_sdk.h', sdk_lib, 'northstar_gui_sdk',
        ['-lgdi32', '-lwinmm', '-lshell32', '-lole32', '-loleaut32', '-luuid', '-limm32',
         '-lversion', '-lsetupapi', '-lbcrypt', '-ladvapi32', '-luser32', '-lws2_32',
         '-lmsimg32', '-lm'],
    )
    if headless_a.is_file():
        _export_windows_dll(
            tc, arch, headless_out, sdk_inc / 'northstar_gui_headless.h', sdk_lib, 'northstar_gui_headless',
            ['-lgdi32', '-lole32', '-loleaut32', '-luuid', '-ladvapi32', '-luser32',
             '-lws2_32', '-lmsimg32', '-lshell32', '-lbcrypt', '-lm'],
        )

    _write_sdk_package_files(out_dir, arch, headless_a.is_file(), is_win=True, semi_static=False)
    sz = merged_a.stat().st_size
    print('    headers: %s , %s' % (sdk_inc / 'northstar_gui_sdk.h', sdk_inc / 'northstar_gui_sdk.hpp'))
    print('    archive: %s (%.2f MiB)' % (merged_a, sz / (1024.0 * 1024.0)))
    print('    cmake  : %s' % (out_dir / 'cmake/NorthstarGui/NorthstarGuiConfig.cmake'))
    if demo_dir is not None:
        print('    starter: %s' % demo_dir)
    return out_dir


REQUIRED_LIBS = [
    'libglib-2.0.a', 'libgobject-2.0.a', 'libgmodule-2.0.a',
    'libpixman-1.a', 'libpng16.a', 'libz.a', 'libharfbuzz.a',
    'libffi.a', 'libpcre2-8.a', 'libintl.a',
]


def _bootstrap_deps(arches, semi_static=False, include_optional=False, force=False):
    """Ensure subprojects, static SDL3, and Windows fontless Cairo exist."""
    missing_sub = any(not tdir.is_dir() for _w, _s, _c, tdir in _subproject_dirs())
    if missing_sub or force:
        fetch_subprojects(force=force, include_optional=include_optional)

    if IS_WIN:
        need_sdl = [arch for arch in arches
                    if force or not (DEPS / ('sdl3-' + arch) / 'lib' / 'libSDL3.a').is_file()]
        if need_sdl:
            sdl_script = ROOT / 'scripts' / 'build_sdl3.py'
            for arch in need_sdl:
                print('== bootstrap: building minimal static SDL3 (%s) ==' % arch)
                run([sys.executable, sdl_script, '--arch=' + arch], env=os.environ.copy())

        need_cairo = []
        for arch in arches:
            if arch == 'x86':
                target_lib = DEPS / 'x86-prefix' / 'lib' / 'libcairo.a'
            elif arch == 'arm64':
                target_lib = DEPS / 'cairo-1.18.0' / 'build-nofont-arm64' / 'src' / 'libcairo.a'
            else:
                target_lib = DEPS / 'cairo-1.18.0' / 'build-nofont' / 'src' / 'libcairo.a'
            if force or not target_lib.is_file():
                need_cairo.append(arch)
        if need_cairo:
            cairo_script = ROOT / 'scripts' / 'build_cairo_nofont.py'
            for arch in need_cairo:
                print('== bootstrap: building minimal nofont static Cairo (%s) ==' % arch)
                run([sys.executable, cairo_script, '--arch=' + arch], env=os.environ.copy())
    elif semi_static:
        for arch in arches:
            sdl_lib = DEPS / ('sdl3-linux-' + arch) / 'lib' / 'libSDL3.a'
            if force or not sdl_lib.is_file():
                print('== bootstrap: building minimal static Linux SDL3 (%s) ==' % arch)
                cmd = [sys.executable, ROOT / 'scripts' / 'build_sdl3.py', '--arch=' + arch]
                if BUILD_ROOT != ROOT:
                    cmd += ['--build-root', str(BUILD_ROOT)]
                run(cmd, env=os.environ.copy())


def doctor(arch='x64', semi_static=False):
    """Preflight: verify the toolchain, static archives, subprojects and inputs exist."""
    arches = ['x64', 'x86'] if arch == 'all' else [arch]
    print('== doctor: environment check (arch=%s) ==' % arch)
    print('    ROOT  : %s' % ROOT)
    if IS_WIN:
        if 'x64' in arches:
            print('    UCRT  : %s' % UCRT)
        if 'x86' in arches:
            print('    MINGW32: %s' % MINGW32)
        if 'arm64' in arches:
            print('    CLANGARM64: %s' % CLANGARM64)
    ok = True

    def chk(label, path):
        nonlocal ok
        exists = Path(path).exists()
        print('  [%s] %-32s %s' % ('OK' if exists else 'MISS', label, path))
        if not exists:
            ok = False

    if IS_WIN:
        for a in arches:
            tc = toolchain_root(a)
            tag = ' (%s)' % a if len(arches) > 1 or a != 'x64' else ''
            for tool in ('meson.exe', 'ninja.exe', 'cmake.exe'):
                chk(tool + tag, tc / 'bin' / tool)
            chk('objdump.exe' + tag, _tc_tool(tc, 'objdump.exe'))
            cc = _detect_c_compiler(tc, a)
            chk(cc.name + tag, cc)
    else:
        tools = ('meson', 'ninja', 'clang', 'otool', 'pkg-config') if HOST_OS == 'darwin' else ('meson', 'ninja', 'gcc', 'readelf', 'pkg-config')
        for tool in tools:
            p = shutil.which(tool)
            chk(tool, p or tool)
    chk('python', sys.executable)
    chk('upstream/ (snapshot)', UPSTREAM)
    chk('overlay/ (customizations)', OVERLAY)
    chk('tests/fixtures/index.html', FIXTURE_INDEX)
    missing_sub = False
    for wrap, _sec, _cfg, tdir in _subproject_dirs():
        if not tdir.is_dir():
            missing_sub = True
        chk('subproject: ' + tdir.name, tdir)
    if missing_sub:
        print('    hint: run `python scripts/build.py --bootstrap` or `--fetch-subprojects`')
    if IS_WIN:
        if 'x64' in arches:
            for lib in REQUIRED_LIBS:
                chk('lib (x64): ' + lib, UCRT / 'lib' / lib)
            chk('cairo build-nofont .a (x64)',
                DEPS / 'cairo-1.18.0' / 'build-nofont' / 'src' / 'libcairo.a')
            chk('sdl3 minimal header (x64)',
                DEPS / 'sdl3-x64' / 'include' / 'SDL3' / 'SDL.h')
            chk('sdl3 minimal static .a (x64)',
                DEPS / 'sdl3-x64' / 'lib' / 'libSDL3.a')
        if 'arm64' in arches:
            for lib in REQUIRED_LIBS:
                chk('lib (arm64): ' + lib, CLANGARM64 / 'lib' / lib)
            chk('cairo build-nofont .a (arm64)',
                DEPS / 'cairo-1.18.0' / 'build-nofont-arm64' / 'src' / 'libcairo.a')
            chk('sdl3 minimal header (arm64)',
                DEPS / 'sdl3-arm64' / 'include' / 'SDL3' / 'SDL.h')
            chk('sdl3 minimal static .a (arm64)',
                DEPS / 'sdl3-arm64' / 'lib' / 'libSDL3.a')
        if 'x86' in arches:
            glib_x86_dir = (X86_PREFIX / 'lib'
                            if (X86_PREFIX / 'lib' / 'libglib-2.0.a').is_file()
                            else (MINGW32 / 'lib'))
            for lib in ('libglib-2.0.a', 'libgobject-2.0.a', 'libgmodule-2.0.a'):
                chk('glib (x86): ' + lib, glib_x86_dir / lib)
            for lib in ('libz.a', 'libffi.a', 'libpcre2-8.a'):
                chk('lib (x86): ' + lib, MINGW32 / 'lib' / lib)
            for lib in ('libcairo.a', 'libpixman-1.a', 'libpng16.a'):
                chk('x86-prefix: ' + lib, X86_PREFIX / 'lib' / lib)
            chk('sdl3 minimal header (x86)',
                DEPS / 'sdl3-x86' / 'include' / 'SDL3' / 'SDL.h')
            chk('sdl3 minimal static .a (x86)',
                DEPS / 'sdl3-x86' / 'lib' / 'libSDL3.a')
        elif (DEPS / 'sdl3-x86' / 'lib' / 'libSDL3.a').exists():
            print('  [OK] %-32s %s' % ('sdl3 minimal static .a (x86)',
                                       DEPS / 'sdl3-x86' / 'lib' / 'libSDL3.a'))
    else:
        pkgs = ['glib-2.0', 'gobject-2.0', 'gio-2.0', 'cairo',
                'harfbuzz', 'fribidi', 'fontconfig', 'freetype2']
        if not semi_static:
            pkgs.append('sdl3')
        for pkg in pkgs:
            r = subprocess.run(['pkg-config', '--exists', pkg])
            print('  [%s] %-32s %s' % ('OK' if r.returncode == 0 else 'MISS', 'pkg: ' + pkg, pkg))
            if r.returncode != 0:
                ok = False
        if semi_static:
            sdl_a = DEPS / ('sdl3-linux-' + arches[0]) / 'lib' / 'libSDL3.a'
            chk('sdl3 minimal static .a (%s)' % arches[0], sdl_a)
    print('== doctor: %s ==' % ('ALL OK' if ok else 'MISSING ITEMS ABOVE'))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--target', choices=['offline', 'lite', 'baseline'],
                    default='offline')
    ap.add_argument('--arch', choices=['x64', 'x86', 'arm64', 'all'], default='x64',
                    help='target architecture: x64, x86 (Win MinGW32), arm64 (Linux/macOS), or all (Win x64+x86)')
    ap.add_argument('--build-root', default=None,
                    help='override root for stage/ and build dirs (e.g. ~/.cache/ns-build on WSL2)')
    ap.add_argument('--verify', action='store_true')
    ap.add_argument('--doctor', action='store_true',
                    help='check toolchain / static libs / subprojects / inputs, then exit')
    ap.add_argument('--bootstrap', action='store_true',
                    help='auto-fetch missing subprojects and build missing SDL3 / Cairo deps before building')
    ap.add_argument('--fetch-subprojects', action='store_true',
                    help='download and patch required upstream/subprojects via codeload HTTPS')
    ap.add_argument('--all-subprojects', action='store_true',
                    help='also fetch optional subprojects (pdfjs-dist, wamr) with --fetch-subprojects')
    ap.add_argument('--force', action='store_true',
                    help='re-download existing subprojects when used with --fetch-subprojects')
    ap.add_argument('--opt', choices=['s', '2', '3'], default='s',
                    help='Meson optimization level (default: s for compact single exe)')
    ap.add_argument('--lto', action='store_true',
                    help='enable Clang + lld + llvm-ar LTO build')
    ap.add_argument('--export-sdk', action='store_true',
                    help='export standalone C/C++ SDK (header + merged static lib + starter project)')
    ap.add_argument('--sdk-dir', default=None,
                    help='output directory for --export-sdk (default: dist/sdk)')
    ap.add_argument('--semi-static', action='store_true',
                    help='Linux only: link minimal static libSDL3.a + libseccomp/fribidi/libthai')
    ap.add_argument('--http-backend', choices=['system', 'none'], default='system',
                    help='built-in window.host.fetch() backend (default: system)')
    ap.add_argument('--hooks', default=None,
                    help='override official source hooks (comma-separated; '
                         'default comes from HOOKS_BY_TARGET)')
    ap.add_argument('--upstream', default=None,
                    help='override the upstream snapshot dir (upgrade rehearsal)')
    ap.add_argument('--dist', default=None,
                    help='override the delivery output dir')
    ap.add_argument('--expect-md5', default=None,
                    help='expected render md5 (defaults to the delivery baseline)')
    ap.add_argument('--no-md5-gate', action='store_true',
                    help='skip the exact md5 match (new upstream may render '
                         'differently; determinism is still checked)')
    a = ap.parse_args()

    global UPSTREAM, DIST, EXPECT_MD5_OVERRIDE, BUILD_ROOT, STAGE
    if a.upstream:
        UPSTREAM = Path(a.upstream).resolve()
    if a.dist:
        DIST = Path(a.dist).resolve()
    if a.build_root:
        BUILD_ROOT = Path(a.build_root).expanduser().resolve()
        STAGE = BUILD_ROOT / 'stage'
    if a.expect_md5:
        EXPECT_MD5_OVERRIDE = a.expect_md5.upper()

    arches = ['x64', 'x86'] if a.arch == 'all' else [a.arch]
    if a.bootstrap:
        _bootstrap_deps(arches, semi_static=(not IS_WIN) and a.semi_static,
                        include_optional=a.all_subprojects, force=a.force)

    if a.fetch_subprojects and not a.bootstrap:
        fetch_subprojects(force=a.force, include_optional=a.all_subprojects)
        if not a.verify and not a.doctor:
            return

    if a.doctor:
        sys.exit(doctor(arch=a.arch, semi_static=a.semi_static))

    if a.target == 'baseline':
        print('baseline: official snapshot at %s (read-only).' % UPSTREAM)
        print('The GTK4 baseline image already exists at %s.' % (ART / 'baseline-lite1.png'))
        print('Building the GTK4 target needs a full GTK4 dev environment; skipped.')
        return

    hooks = ([h for h in a.hooks.split(',') if h] if a.hooks is not None
             else HOOKS_BY_TARGET[a.target])
    print('    hooks: %s' % (', '.join(hooks) if hooks else '(none)'))
    stage_sync(hooks, use_dwrite=IS_WIN)
    # Portable COFF static SDK archive should be built without LLVM LTO bitcode
    # so both gcc and clang downstream projects can link it directly.
    use_lto = a.lto
    if a.export_sdk and use_lto:
        print('    note: --export-sdk builds portable COFF objects (disabling --lto)')
        use_lto = False

    for arch in arches:
        arch_lto = use_lto and (arch == 'x64')
        use_semi = (not IS_WIN) and a.semi_static
        exe = setup_and_build(a.target, a.target == 'offline', hooks,
                              opt=a.opt, use_lto=arch_lto, arch=arch,
                              semi_static=use_semi,
                              http_backend=a.http_backend)
        if a.verify:
            gate_deps(exe, a.target == 'offline', arch=arch, semi_static=use_semi)
            if a.no_md5_gate:
                expect = None
            elif EXPECT_MD5_OVERRIDE:
                expect = EXPECT_MD5_OVERRIDE
            elif IS_WIN:
                expect = EXPECT_MD5 if arch in ('x64', 'x86', 'arm64') else None
            elif HOST_OS == 'darwin':
                expect = EXPECT_MD5_DARWIN.get(arch)
            else:
                expect = EXPECT_MD5_LINUX if arch in ('x64', 'arm64') else None
            got = gate_render(exe, a.target, expect, arch=arch)
            if a.target == 'offline' and IS_WIN and arch == 'x64':
                deliver(exe, got)
            print('== ALL GATES PASSED (%s/%s/%s) ==' % (a.target, HOST_OS, arch))
        if a.export_sdk:
            bdir = build_dir_for(a.target, arch=arch, use_lto=arch_lto, semi_static=use_semi)
            sdk_out = Path(a.sdk_dir) if a.sdk_dir else (DIST / 'sdk')
            demo_out = None if a.sdk_dir else (DIST / 'sdk-demo')
            export_sdk(bdir, sdk_out, arch=arch, semi_static=use_semi, demo_dir=demo_out)
    if not a.verify and not a.export_sdk:
        print('== done (no --verify; skipping gate) ==')


if __name__ == '__main__':
    main()
