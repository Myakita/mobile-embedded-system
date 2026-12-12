#!/usr/bin/env bash
# emulator/interface/gpio.cpp uses the libgpiod v2 C++ API (chip::prepare_request(),
# line_settings). Ubuntu 24.04's apt package is still v1.6, which doesn't have that
# API at all. This script is idempotent: it checks the installed version first and
# only builds v2 from upstream source (Meson) if apt gave us something older.
#
# Requires meson, ninja-build and pkg-config on top of a normal build toolchain.
set -euo pipefail

REQUIRED_MAJOR=2
LIBGPIOD_REF="v2.3.1"

installed_version="$(pkg-config --modversion libgpiodcxx 2>/dev/null \
    || pkg-config --modversion libgpiod 2>/dev/null \
    || echo "0")"
installed_major="${installed_version%%.*}"

if [ "${installed_major}" -ge "${REQUIRED_MAJOR}" ] 2>/dev/null; then
    echo "libgpiod ${installed_version} already satisfies >= ${REQUIRED_MAJOR}.0, skipping build"
    exit 0
fi

echo "libgpiod ${installed_version} is older than ${REQUIRED_MAJOR}.0, building ${LIBGPIOD_REF} from source"

workdir="$(mktemp -d)"
trap 'rm -rf "${workdir}"' EXIT

git clone --depth 1 --branch "${LIBGPIOD_REF}" https://github.com/brgl/libgpiod.git "${workdir}/libgpiod"
cd "${workdir}/libgpiod"
# --libdir=lib is deliberate. Without it Meson derives the library directory from dpkg-dev
# (multiarch, e.g. lib/aarch64-linux-gnu); when dpkg-dev is absent and /usr/lib64 exists
# (a bare container) it picks /usr/local/lib64, which is on neither pkg-config's search
# path nor ld.so's, so the build passes and the next `cmake` / the binary cannot find it.
# /usr/local/lib is on both.
meson setup build --prefix=/usr/local --libdir=lib -Dbindings-cxx=enabled -Dtools=disabled -Dtests=disabled
ninja -C build
sudo ninja -C build install
sudo ldconfig
