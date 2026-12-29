# Contributing

Thank you for contributing to Northstar GUI!

## Core Principle

Keep **`upstream/` strictly read-only**. All local changes belong in:

- `overlay/` — shell, platform abstraction, Windows DirectWrite backend, offline shims, and Meson overrides
- `overlay/patches/` — minimal, upgrade-safe `.patch` files applied only inside `build/stage/`
- `scripts/` — build driver, subproject fetchers, and verification gates
- `docs/` — architecture and workflow documentation

## Local Private Files

Place private HTML samples, local notes, or machine-specific configs under
`private/` (ignored by `.gitignore`). Never commit personal paths or private
samples into tracked files.

## Verification Before Opening a PR

### Windows (MSYS2 UCRT64)
```powershell
python scripts/build.py --doctor
python scripts/build.py --target=offline --verify
```

### Linux / WSL2 (Ubuntu 26.04+; use Docker on Ubuntu 24.04 LTS)
```bash
sudo apt install -y meson ninja-build cmake gcc g++ pkg-config binutils \
  libglib2.0-dev libcairo2-dev libharfbuzz-dev libfribidi-dev libthai-dev \
  libfontconfig1-dev libfreetype-dev libseccomp-dev \
  libsdl3-dev fonts-noto-cjk \
  libcurl4-openssl-dev libpsl-dev libsqlite3-dev libssl-dev
python3 scripts/build.py --bootstrap --target=offline --verify --build-root ~/.cache/ns-build
```

## License

By contributing, you agree that your contributions will be licensed under
`GPL-3.0-or-later`.
