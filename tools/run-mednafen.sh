#!/usr/bin/env bash
# Launch a disc image in Mednafen with the 4 MB RAM cart.
# Used by CLion's "Kretsa (Mednafen)" run configuration; works from any shell.
#
#   tools/run-mednafen.sh path/to/kretsa.cue
#
# Which Mednafen, in order: $MEDNAFEN, the path in .mednafen-path at the repo
# root (git-ignored; Windows or WSL path), winget's install, `mednafen` on PATH.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
cue="${1:?usage: run-mednafen.sh image.cue}"
if [ -z "${MEDNAFEN:-}" ] && [ -s "$repo/.mednafen-path" ]; then
    MEDNAFEN="$(head -1 "$repo/.mednafen-path" | tr -d '\r')"
    case "$MEDNAFEN" in [A-Za-z]:\\*|[A-Za-z]:/*) MEDNAFEN="$(wslpath -u "$MEDNAFEN")" ;; esac
fi
[ -f "$cue" ] || { echo "no such image: $cue" >&2; exit 1; }

args=(-ss.cart extram4 -force_module ss)

find_windows_mednafen() {
    command -v cmd.exe >/dev/null || return 1
    local lad
    lad="$(cmd.exe /c 'echo %LOCALAPPDATA%' 2>/dev/null | tr -d '\r')"
    [ -n "$lad" ] || return 1
    lad="$(wslpath -u "$lad")"
    # winget install location, then any mednafen.exe on the Windows PATH
    local exe
    exe="$(ls -d "$lad"/Microsoft/WinGet/Packages/MednafenTeam.Mednafen_*/mednafen.exe 2>/dev/null | head -1)"
    if [ -z "$exe" ]; then
        exe="$(cmd.exe /c 'where mednafen' 2>/dev/null | tr -d '\r' | head -1)"
        [ -n "$exe" ] && exe="$(wslpath -u "$exe")"
    fi
    [ -n "$exe" ] && echo "$exe"
}

exe="${MEDNAFEN:-}"
if [ -z "$exe" ]; then
    exe="$(find_windows_mednafen || true)"
fi
if [ -z "$exe" ]; then
    exe="$(command -v mednafen || true)"
fi
[ -n "$exe" ] || { echo "mednafen not found; install it (winget install MednafenTeam.Mednafen) or set MEDNAFEN" >&2; exit 1; }

if [[ "$exe" == *.exe ]]; then
    # Windows build: give it a Windows path to the image.
    image="$(wslpath -w "$(realpath "$cue")")"
    fw="$(dirname "$exe")/firmware"
    if ! ls "$fw"/mpr-17933.bin "$fw"/sega_101.bin >/dev/null 2>&1; then
        echo "warning: no Saturn BIOS in $(wslpath -w "$fw")" >&2
        echo "         Mednafen needs mpr-17933.bin (US/EU) or sega_101.bin (JP) there." >&2
    fi
else
    image="$(realpath "$cue")"
fi

# Mednafen names backup memory files after the disc's contents, so each build
# would start without the cues saved in the last one. Its settings file for this
# game alone gives them one name.
base="$(dirname "$exe")"
[[ "$exe" == *.exe ]] || base="${MEDNAFEN_HOME:-$HOME/.mednafen}"
override="$base/pgconfig/$(basename "$cue" .cue).ss.cfg"
if [ ! -e "$override" ]; then
    mkdir -p "$base/pgconfig" && echo 'filesys.fname_sav %f.%x' > "$override" ||
        echo "warning: could not write $override; cues won't outlast this build" >&2
fi

echo "$exe ${args[*]} $image"
exec "$exe" "${args[@]}" "$image"
