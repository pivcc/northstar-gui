#!/usr/bin/env python3
"""Package a macOS northstar-gui binary into a relocatable .app bundle.

Copies all non-system dylibs (Homebrew / /usr/local / @rpath) recursively into
Contents/Frameworks/, rewrites install names via install_name_tool, ad-hoc
codesigns every Mach-O file (required on Apple Silicon), and verifies zero
external non-system dylib paths remain.

Usage:
    python3 scripts/bundle_macos.py --exe path/to/northstar-gui --out dist/macos-arm64
"""
import argparse
import os
import shutil
import stat
import subprocess
import sys
from pathlib import Path

SYSTEM_PREFIXES = ('/System/Library/', '/usr/lib/')


def run(cmd):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       encoding='utf-8', errors='replace')
    if r.returncode != 0:
        raise SystemExit('FAILED: %s\n%s\n%s' % (' '.join(str(c) for c in cmd), r.stdout, r.stderr))
    return r


def list_deps(macho_path):
    out = run(['otool', '-L', macho_path]).stdout
    deps = []
    for line in out.splitlines()[1:]:
        line = line.strip()
        if not line:
            continue
        deps.append(line.split(' (', 1)[0])
    return deps


def list_rpaths(macho_path):
    out = run(['otool', '-l', macho_path]).stdout
    rpaths = []
    lines = out.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == 'cmd LC_RPATH' and i + 2 < len(lines):
            for j in range(i + 1, min(i + 5, len(lines))):
                s = lines[j].strip()
                if s.startswith('path '):
                    rpaths.append(s[5:].split(' (', 1)[0])
                    break
    return rpaths


def resolve_dep(dep, owner_path, rpaths):
    if dep.startswith(SYSTEM_PREFIXES):
        return None
    if dep.startswith('@loader_path/'):
        cand = owner_path.parent / dep[len('@loader_path/'):]
        return cand if cand.is_file() else None
    if dep.startswith('@executable_path/'):
        return None
    if dep.startswith('@rpath/'):
        rel = dep[len('@rpath/'):]
        for rp in rpaths:
            rp_dir = Path(rp.replace('@loader_path', str(owner_path.parent)))
            cand = rp_dir / rel
            if cand.is_file():
                return cand
        for fallback in ('/opt/homebrew/lib', '/usr/local/lib'):
            cand = Path(fallback) / rel
            if cand.is_file():
                return cand
        raise SystemExit('cannot resolve @rpath dylib %s from %s (rpaths=%s)' % (dep, owner_path, rpaths))
    p = Path(dep)
    if p.is_file():
        return p
    raise SystemExit('missing dylib %s referenced by %s' % (dep, owner_path))


def make_writable(p):
    mode = p.stat().st_mode
    if not (mode & stat.S_IWUSR):
        p.chmod(mode | stat.S_IWUSR)


def build_bundle(exe_path, out_dir, app_name='NorthstarGUI', version='1.2.0',
                 bundle_id='io.github.pivcc.northstar-gui'):
    exe_path = Path(exe_path).resolve()
    if not exe_path.is_file():
        raise SystemExit('missing executable: %s' % exe_path)
    version = str(version).strip()
    if version.startswith('v') and len(version) > 1 and version[1].isdigit():
        version = version[1:]

    app_dir = Path(out_dir).resolve() / (app_name + '.app')
    contents = app_dir / 'Contents'
    macos_dir = contents / 'MacOS'
    fw_dir = contents / 'Frameworks'
    res_dir = contents / 'Resources'
    if app_dir.exists():
        shutil.rmtree(app_dir)
    for d in (macos_dir, fw_dir, res_dir):
        d.mkdir(parents=True, exist_ok=True)

    dst_exe = macos_dir / 'northstar-gui'
    shutil.copy2(exe_path, dst_exe)
    dst_exe.chmod(0o755)

    plist = f'''<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key>
  <string>northstar-gui</string>
  <key>CFBundleIdentifier</key>
  <string>{bundle_id}</string>
  <key>CFBundleName</key>
  <string>{app_name}</string>
  <key>CFBundleDisplayName</key>
  <string>Northstar GUI</string>
  <key>CFBundlePackageType</key>
  <string>APPL</string>
  <key>CFBundleShortVersionString</key>
  <string>{version}</string>
  <key>CFBundleVersion</key>
  <string>{version}</string>
  <key>LSMinimumSystemVersion</key>
  <string>13.0</string>
  <key>NSHighResolutionCapable</key>
  <true/>
</dict>
</plist>
'''
    (contents / 'Info.plist').write_text(plist, encoding='utf-8')

    # Breadth-first copy of all non-system dylibs.
    copied = {}   # resolved source Path -> bundle destination Path
    queue = [(dst_exe, exe_path)]
    rewrites = {}  # bundle Path -> list of (old_dep, new_dep)

    while queue:
        bundle_file, orig_file = queue.pop(0)
        is_exe = (bundle_file == dst_exe)
        rpaths = list_rpaths(orig_file)
        file_rewrites = []
        for dep in list_deps(orig_file):
            if dep.startswith(SYSTEM_PREFIXES):
                continue
            # Skip self-reference id if otool lists it.
            if not is_exe and Path(dep).name == bundle_file.name:
                continue
            src = resolve_dep(dep, orig_file, rpaths)
            if src is None:
                continue
            src_real = src.resolve()
            dst_name = Path(dep).name
            dst_lib = fw_dir / dst_name
            if src_real not in copied:
                if dst_lib.exists():
                    # Two paths pointed to distinct files sharing a basename; check by name.
                    if copied.get(src_real) != dst_lib:
                        pass
                else:
                    shutil.copy2(src_real, dst_lib)
                    make_writable(dst_lib)
                copied[src_real] = dst_lib
                queue.append((dst_lib, src_real))
            new_dep = ('@executable_path/../Frameworks/' if is_exe else '@loader_path/') + copied[src_real].name
            file_rewrites.append((dep, new_dep))
        rewrites[bundle_file] = file_rewrites

    # Rewrite install names and IDs.
    for bundle_file, pairs in rewrites.items():
        if bundle_file != dst_exe:
            run(['install_name_tool', '-id', '@loader_path/' + bundle_file.name, bundle_file])
        for old_dep, new_dep in pairs:
            if old_dep != new_dep:
                run(['install_name_tool', '-change', old_dep, new_dep, bundle_file])

    # Ad-hoc codesign every bundled dylib first, then the app bundle.
    for dst_lib in sorted(fw_dir.glob('*.dylib')):
        run(['codesign', '--force', '--sign', '-', '--timestamp=none', dst_lib])
    run(['codesign', '--force', '--deep', '--sign', '-', '--timestamp=none', app_dir])

    # Strict verification gate: zero external non-system dylib references.
    bad = []
    for target in [dst_exe] + sorted(fw_dir.glob('*.dylib')):
        for dep in list_deps(target):
            if dep.startswith(SYSTEM_PREFIXES):
                continue
            if dep.startswith('@executable_path/../Frameworks/'):
                name = dep[len('@executable_path/../Frameworks/'):]
                if (fw_dir / name).is_file():
                    continue
            if dep.startswith('@loader_path/'):
                name = dep[len('@loader_path/'):]
                if (fw_dir / name).is_file():
                    continue
            bad.append(f'{target.name} -> {dep}')
    if bad:
        raise SystemExit('BUNDLE HAS EXTERNAL/MISSING DYLIB REFS:\n  ' + '\n  '.join(bad))

    run(['codesign', '--verify', '--deep', '--strict', app_dir])
    n_fw = len(list(fw_dir.glob('*.dylib')))
    total_bytes = sum(p.stat().st_size for p in app_dir.rglob('*') if p.is_file())
    print('== macOS bundle OK: %s (%d bundled dylibs, %.2f MiB, ad-hoc signed) ==' %
          (app_dir, n_fw, total_bytes / (1024.0 * 1024.0)))
    return app_dir


def _default_version():
    vf = Path(__file__).resolve().parents[1] / 'VERSION'
    if vf.is_file():
        v = vf.read_text(encoding='utf-8').strip()
        if v:
            return v[1:] if (v.startswith('v') and len(v) > 1 and v[1].isdigit()) else v
    return '1.2.0'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', required=True, help='path to built northstar-gui Mach-O executable')
    ap.add_argument('--out', required=True, help='output directory for NorthstarGUI.app')
    ap.add_argument('--app-name', default='NorthstarGUI')
    ap.add_argument('--version', default=_default_version())
    ap.add_argument('--bundle-id', default='io.github.pivcc.northstar-gui')
    a = ap.parse_args()
    if sys.platform != 'darwin':
        raise SystemExit('bundle_macos.py must run on macOS')
    build_bundle(a.exe, a.out, app_name=a.app_name, version=a.version, bundle_id=a.bundle_id)


if __name__ == '__main__':
    main()
