#!/usr/bin/env bash
# Builds the Saturn toolchain inside WSL2 Ubuntu (or any Debian-based Linux):
#   /opt/tool-chains/sh2eb-elf   GCC 14 + binutils for the SH-2 (crosstool-ng,
#                                yaul's official config)
#   libyaul + its host tools     installed into the same prefix
#
# One-time root step (build deps):
#   sudo apt install texinfo help2man curl lzip meson ninja-build gawk \
#     libtool-bin libncurses-dev flex bison autoconf automake build-essential \
#     xorriso unzip python3 cmake rsync
#   sudo mkdir -p /opt/tool-chains && sudo chown "$USER" /opt/tool-chains
#
# Then, as your normal user:  bash tools/toolchain/setup-wsl.sh
# Safe to re-run; finished steps are skipped.
set -euo pipefail

WORK="${SATURN_WORK:-$HOME/saturn}"
PREFIX_ROOT=/opt/tool-chains
PREFIX="$PREFIX_ROOT/sh2eb-elf"
JOBS="$(nproc)"
mkdir -p "$WORK" "$HOME/src"

step() { printf '\n=== %s\n' "$*"; }

# 1. crosstool-ng + toolchain -------------------------------------------------
if [ ! -x "$PREFIX/bin/sh2eb-elf-gcc" ]; then
    cd "$WORK"
    [ -d libyaul-build-scripts ] || git clone https://github.com/ijacquez/libyaul-build-scripts.git
    cd libyaul-build-scripts
    git submodule update --init
    if [ ! -x crosstool-ng/ct-ng ]; then
        step "building crosstool-ng"
        (cd crosstool-ng && ./bootstrap && ./configure --enable-local && make -j"$JOBS")
    fi
    step "building sh2eb-elf toolchain (takes a while)"
    cp configs/sh2eb-elf/native-linux.config .config
    CT_PREFIX="$PREFIX_ROOT" CT_JOBS="$JOBS" crosstool-ng/ct-ng build."$JOBS"
fi
"$PREFIX/bin/sh2eb-elf-gcc" --version | head -1

# 2. libyaul ------------------------------------------------------------------
cd "$WORK"
[ -d libyaul ] || git clone https://github.com/yaul-org/libyaul.git
cd libyaul
git submodule update --init

ENV_FILE="$HOME/.yaul.env"
step "writing $ENV_FILE"
sed \
    -e "s|^export YAUL_INSTALL_ROOT=.*|export YAUL_INSTALL_ROOT=$PREFIX|" \
    -e "s|^export YAUL_BUILD_ROOT=.*|export YAUL_BUILD_ROOT=$WORK/libyaul|" \
    -e "s|^export MAKE_ISO_XORRISOFS=.*|export MAKE_ISO_XORRISOFS=$(command -v xorrisofs)|" \
    yaul.env.in > "$ENV_FILE"
grep -q 'yaul.env' "$HOME/.profile" 2>/dev/null || echo '[ -f "$HOME/.yaul.env" ] && . "$HOME/.yaul.env"' >> "$HOME/.profile"
# shellcheck disable=SC1090
. "$ENV_FILE"
export PATH="$PREFIX/bin:$PATH"

step "building libyaul"
SILENT=1 make -j"$JOBS" install-release
step "building libyaul tools"
SILENT=1 make -j"$JOBS" install-tools

step "done"
ls "$PREFIX"
