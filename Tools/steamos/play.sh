#!/usr/bin/env bash
# Starts the game on SteamOS. Steam calls this file; the launch options of the game in Steam are:
#     "/home/deck/GTASA/play.sh" %command%
# It sets what Start-GtaSaNative.ps1 sets on Windows, because Proton has no PowerShell.
root="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)" || exit 1
if [ $# -eq 0 ]; then
    echo "This file is started by Steam. Write this into the launch options of the game (Properties, Shortcut):"
    echo "    \"$root/play.sh\" %command%"
    exit 1
fi
win() { printf 'Z:%s' "${1//\//\\}"; } # the same path as a Windows program under Proton sees it

export PS2X_PERF_LOG=1 PS2X_GS_ASYNC=1 PS2X_GS_BACKEND=gpu
export PS2X_VU1_ASYNC=2 PS2X_VU1_ASYNC_VBLANK=lag PS2X_VU1_ASYNC_LAG_DEPTH=2 PS2X_VU1_ASYNC_PATH3=1 PS2X_VU1_HLE=1
export PS2X_GS_CSR_NOSYNC=1 PS2X_VSYNC_CATCHUP=1 PS2X_VBLANK_BACKLOG=6 PS2X_IOP_WAIT_REPAY=1
export PS2X_GTA_START="${PS2X_GTA_START:-1}" # the start screen: Play, Settings, Controls; 0 = the game begins at once
unset PS2X_GS_STATS PS2X_TRACE_CALLS PS2X_GS_THREADS PS2X_VFS_REDIRECT

# Saves and settings lie in the folder of the game and not inside Proton's own folders: they stay when Steam throws those away.
mkdir -p "$root/saves/PS2" "$root/Logs"
PS2X_MC0_DIR="$(win "$root/saves/PS2")"; export PS2X_MC0_DIR

# settings.ini next to this file is optional: the same lines as on Windows.
if [ -f "$root/settings.ini" ]; then
    while IFS='=' read -r key value; do
        key="${key//[[:space:]]/}"; value="${value%%#*}"; value="${value//[[:space:]]/}"
        case "$key" in
            MouseSensitivity) name=PS2X_MOUSE_SENS; ok='^[0-9]+(\.[0-9]+)?$' ;;
            InvertMouseY)     name=PS2X_MOUSE_INVERT_Y; ok='^[01]$' ;;
            Fps60)            name=PS2X_GTA_60FPS; ok='^[01]$' ;;
            Widescreen)       name=PS2X_GTA_WIDESCREEN; ok='^[01]$' ;;
            Mods)             name=PS2X_GTA_MODS; ok='^[01]$' ;;
            Fullscreen)       name=PS2X_FULLSCREEN; ok='^[01]$' ;;
            NoColorFilter)    name=PS2X_GTA_POSTFX_OFF; ok='^[01]$' ;;
            NoGhosting)       name=PS2X_GTA_NO_GHOSTING; ok='^[01]$' ;;
            KeyboardPrompts)  name=''; [ "$value" != 1 ] || [ ! -f "$root/game/TEXT/AMERICAN_PCKEYS.GXT" ] || export PS2X_VFS_REDIRECT=TEXT/AMERICAN.GXT=TEXT/AMERICAN_PCKEYS.GXT ;;
            *)                name='' ;;
        esac
        [ -z "$name" ] || { [[ "$value" =~ $ok ]] && export "$name=$value"; }
    done < <(tr -d '\r' < "$root/settings.ini")
fi

cd "$root/game" || exit 1
[ ! -f "$root/Logs/game.log" ] || mv -f "$root/Logs/game.log" "$root/Logs/game-before.log"
exec "$@" "$(win "$root/game/SLUS_209.46")" > "$root/Logs/game.log" 2>&1
