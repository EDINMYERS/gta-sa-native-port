#!/usr/bin/env bash
# Checks whether a handheld or PC with SteamOS (or another Linux) is good enough for this port. There are two ways:
#   1. The finished game comes over from your Windows PC: 5 GB of free space (LEGION.md, next to this file, has the steps).
#   2. The game is built on the device itself: 30 GB of free space. There is no installer for this way yet.
# It only reads: nothing is installed, changed or sent. No name, serial number or path of yours is printed.
# Start:  bash check-my-device.sh
# CHECK_ROOT is only for testing this script on another machine.
R="${CHECK_ROOT:-}"

NEED_GL=45            # OpenGL 4.5
NEED_THREADS=8       # fewer would work too, but the compile would take very long
NEED_RAM_GB=11       # 16 GB devices show less: a part of it belongs to the graphics
NEED_DISK_PLAY=5     # way 1: the finished game is 4.3 GB
NEED_DISK_BUILD=30   # way 2: your disc image, the game, compiler, libraries and room to work; an estimate

read1() { [ -r "$R$1" ] && tr -d '\0' < "$R$1" | head -n 1 | sed 's/[[:space:]]*$//'; }
have()  { command -v "$1" > /dev/null 2>&1; }
line()  { printf '  %-22s %s\n' "$1" "$2"; }
problems_play=(); problems_build=(); notes=()

if [ "$(uname -s)" != Linux ] && [ -z "$R" ]; then
    echo "This check is for SteamOS and other Linux systems. On Windows use 'Play GTA San Andreas.cmd'."
    exit 1
fi

maker=$(read1 /sys/class/dmi/id/sys_vendor); model=$(read1 /sys/class/dmi/id/product_name); family=$(read1 /sys/class/dmi/id/product_version)
os=$(sed -n 's/^PRETTY_NAME=//p' "$R/etc/os-release" 2> /dev/null | tr -d '"')
osver=$(sed -n 's/^VERSION_ID=//p' "$R/etc/os-release" 2> /dev/null | tr -d '"')
arch=$(uname -m)
cpu=$(sed -n 's/^model name[^:]*: //p' "$R/proc/cpuinfo" 2> /dev/null | head -n 1)
threads=$(grep -c '^processor' "$R/proc/cpuinfo" 2> /dev/null); threads=${threads:-0}
ram=$(awk '/^MemTotal/ {printf "%d", $2 / 1048576 + 0.5}' "$R/proc/meminfo" 2> /dev/null); ram=${ram:-0}
disk=$(df -Pk "$HOME" 2> /dev/null | awk 'NR == 2 {printf "%d", $4 / 1048576}'); disk=${disk:-0}
if grep -qw sse4_1 "$R/proc/cpuinfo" 2> /dev/null; then sse4=yes; else sse4=no; fi

gl=unknown
if have glxinfo; then g=$(glxinfo -B 2> /dev/null | sed -n 's/^OpenGL core profile version string: //p'); [ -n "$g" ] && gl=$g; fi
screen=$(cat "$R"/sys/class/drm/card*-eDP-*/modes 2> /dev/null | head -n 1); screen=${screen:-unknown}

proton=$(ls -d "$HOME"/.local/share/Steam/steamapps/common/Proton* "$HOME"/.local/share/Steam/compatibilitytools.d/* 2> /dev/null | sed 's#.*/##' | sort -u | paste -sd ',' - | sed 's/,/, /g')

box=no; { have distrobox && have podman; } && box=yes
sub=yes; if [ "$box" = yes ] && ! grep -q "^$(id -un):" "$R/etc/subuid" 2> /dev/null; then sub=no; fi

echo
echo "GTA San Andreas port: check of this device"
echo
line "Device"           "${maker:-unknown} ${model:-} ${family:-}"
line "System"           "${os:-unknown} ${osver:-}"
line "Processor"        "${cpu:-unknown}, $threads threads, SSE4.1: $sse4"
line "Memory"           "$ram GB for the system"
line "Free disk space"  "$disk GB in your home folder"
line "Screen"           "$screen"
line "OpenGL"           "$gl"
line "Proton"           "${proton:-none found (Steam downloads it when it is needed)}"
line "distrobox, podman" "$box"
echo

[ "$arch" = x86_64 ] || { problems_play+=("the processor is not x86-64 ($arch)"); problems_build+=("the processor is not x86-64 ($arch)"); }
if [ "$sse4" = no ]; then problems_play+=("the processor has no SSE4.1"); problems_build+=("the processor has no SSE4.1"); fi
[ "$disk" -ge "$NEED_DISK_PLAY" ]  || problems_play+=("only $disk GB free, $NEED_DISK_PLAY GB needed")
[ "$disk" -ge "$NEED_DISK_BUILD" ] || problems_build+=("only $disk GB free, $NEED_DISK_BUILD GB needed")
[ "$threads" -ge "$NEED_THREADS" ] || problems_build+=("only $threads processor threads, $NEED_THREADS wanted")
[ "$ram" -ge "$NEED_RAM_GB" ]      || problems_build+=("only $ram GB memory, $NEED_RAM_GB GB wanted")
[ "$box" = yes ]                   || problems_build+=("distrobox and podman are missing (SteamOS has them from version 3.5 on)")
[ "$sub" = yes ]                   || notes+=("podman may need one more setting (/etc/subuid has no entry for your user)")
[ "$gl" = unknown ]                && notes+=("the OpenGL version could not be read; the game needs 4.5, AMD handhelds with a current SteamOS should have 4.6")
glnum=$(printf "%s" "$gl" | sed -n "s/^\([0-9]\)\.\([0-9]\).*/\1\2/p")
if [ -n "$glnum" ] && [ "$glnum" -lt "$NEED_GL" ]; then problems_play+=("only OpenGL ${gl%% *}, 4.5 needed"); problems_build+=("only OpenGL ${gl%% *}, 4.5 needed"); fi

say() { # title, problems...
    local t=$1; shift
    if [ $# -eq 0 ]; then echo "  YES  $t"; else echo "  NO   $t"; for p in "$@"; do echo "         - $p"; done; fi
}
echo "Is the device good enough?"
say "Way 1: the finished game comes over from your Windows PC and needs $NEED_DISK_PLAY GB of free space here." "${problems_play[@]}"
say "Way 2: the game is built on this device itself and needs $NEED_DISK_BUILD GB of free space here." "${problems_build[@]}"
for n in "${notes[@]}"; do echo "  Note: $n"; done
echo
echo "This looks only at the device. Nobody has played the port on SteamOS yet."
echo "The steps of way 1 are in Tools/steamos/LEGION.md on the page of the project. Way 2 has no installer yet."
echo "Did you try it? Tell us what happened, with a photo or a copy of this text."
