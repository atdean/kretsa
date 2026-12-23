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

# Settings for this game alone, in a file of Mednafen's of its own. A setting
# already in there stays as it is, so change them in that file to taste.
#
# The picture: every pixel of ours two pixels (three on a 4K screen) wide and
# high. By default Mednafen stretches the picture to a television's shape by a
# fraction and blurs it, which doubles some rows and columns and not others.
# With these two its nominal size is 352x240, half of ours, hence scale 4 or 6.
#
# Backup memory: its files are named after the disc's contents, so each build
# would start without the cues saved in the last one. This gives them one name.
base="$(dirname "$exe")"
[[ "$exe" == *.exe ]] || base="${MEDNAFEN_HOME:-$HOME/.mednafen}"
override="$base/pgconfig/$(basename "$cue" .cue).ss.cfg"
screen_size() {         # of the first screen, in real pixels: "1920 1080"
    if [[ "$exe" == *.exe ]]; then
        powershell.exe -NoProfile -Command \
            '$v = Get-CimInstance Win32_VideoController | Where-Object CurrentHorizontalResolution | Select-Object -First 1; "$($v.CurrentHorizontalResolution) $($v.CurrentVerticalResolution)"' \
            2>/dev/null </dev/null | tr -d '\r' | head -1
    else
        xrandr --current 2>/dev/null | sed -n 's/^.* connected[^0-9]*\([0-9]*\)x\([0-9]*\)+.*/\1 \2/p' | head -1
    fi
}

set_once() {            # setting, value: unless the file has it
    grep -q "^$1 " "$override" 2>/dev/null || echo "$1 $2" >> "$override"
}

if mkdir -p "$base/pgconfig" && touch "$override"; then
    set_once filesys.fname_sav '%f.%x'
    if ! grep -q '^ss.xscale ' "$override"; then
        read -r sw sh < <(screen_size) || true
        scale=2
        [[ "${sw:-}" =~ ^[0-9]+$ && "${sh:-}" =~ ^[0-9]+$ ]] || { sw=1920; sh=1080; }
        [ "$sw" -ge 2300 ] && [ "$sh" -ge 1560 ] && scale=3
        [ "$sw" -lt 1408 ] || [ "$sh" -lt 1000 ] && scale=1
        set_once ss.xscale $((scale * 2))
        set_once ss.yscale $((scale * 2))
    fi
    set_once ss.correct_aspect 0
    set_once ss.h_overscan 1
    set_once ss.videoip 0
else
    echo "warning: could not write $override: blurry picture, and cues won't outlast this build" >&2
fi

echo "$exe ${args[*]} $image"
exec "$exe" "${args[@]}" "$image"
