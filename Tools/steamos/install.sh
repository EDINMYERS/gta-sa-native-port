#!/usr/bin/env bash
# Fetches the game from your own PC into your home folder. Send-ToLegion.ps1 on the PC hands this file out and fills in the next two lines.
# The second one is the SHA-256 of the list of files, and the list has the SHA-256 of every file: compare this script with what the PC
# shows (sha256sum), and nothing else can be put in on the way.
BASE='@BASE@'
LISTSUM='@LISTSUM@'
# It writes only into ~/GTASA (another place: GTASA_DIR). It needs no password and changes nothing in the system.
# Started again, it goes on where it stopped: files that are complete are not fetched twice.

say()  { printf '%s\n' "$@"; }
stop() { printf '\n%s\n' "$*" >&2; exit 1; }
sum()  { sha256sum < "$1" | cut -d ' ' -f 1; }
size() { stat -c %s "$1" 2> /dev/null || echo 0; }

# fetch <address> <file> <bytes>: goes on with a file that was left half finished; takes no more than these bytes, whatever comes
fetch() { local at; at=$(size "$2"); curl -fsS --connect-timeout 10 --speed-limit 1000 --speed-time 60 -C "$at" "$BASE/$1" | head -c $(($3 - at)) >> "$2"; }

get_file() { # <number> <size> <path>
    local part="$root/$3.part" try
    mkdir -p "$(dirname "$part")" || return 1
    [ "$(size "$part")" -le "$2" ] || rm -f "$part"
    if [ "$2" -eq 0 ]; then : > "$part"; fi
    for try in 1 2 3 4 5; do
        [ "$(size "$part")" -lt "$2" ] || break
        [ "$try" = 1 ] || sleep 3
        fetch "f/$1" "$part" "$2"
    done
    [ "$(size "$part")" -eq "$2" ] && mv -f "$part" "$root/$3"
}

main() {
    local root="${GTASA_DIR:-$HOME/GTASA}" list n=0 all=0 have=0 count=0 need=0 free round hash bytes path bad
    [ "$(uname -s)" = Linux ] || [ -n "${GTASA_TEST:-}" ] || stop "This is for SteamOS and other Linux systems."
    [[ "$BASE" =~ ^(http|file):// ]] || stop "This file does not work alone. Start \"Send to my Legion.cmd\" on your PC: it shows the line to write here."
    [ "$(id -u)" != 0 ] || stop "Please start it without sudo: the game belongs into your own home folder."
    for n in curl sha256sum stat df; do command -v "$n" > /dev/null || stop "The program $n is missing on this device."; done
    mkdir -p "$root" || stop "The folder $root cannot be made."
    if command -v flock > /dev/null; then # two at the same time would write into the same files
        exec 9> "$root/.lock"; flock -n 9 || stop "This runs already in another window. Wait for that one."
    fi
    list="$root/.list"; rm -f "$list"
    fetch list "$list" 1000000
    [ -s "$list" ] || stop "Your PC does not answer. Is the window on the PC still open, and are both in the same network? If it was started again since, write its new lines."
    [ "$(sum "$list")" = "$LISTSUM" ] || stop "The list of files did not arrive in one piece. Write again:  bash gta.sh"
    say "" "GTA San Andreas, from your PC to this device." "Folder: $root" ""

    # What the PC says is only believed when it looks like a file of the game.
    n=0
    while read -r hash bytes path; do
        [[ "$hash" =~ ^[0-9a-f]{64}$ && "$bytes" =~ ^(0|[1-9][0-9]{0,10})$ && "$path" != *..* ]] && [[ "$path" =~ ^[A-Za-z0-9_][A-Za-z0-9_./\ -]*$ || "$path" == saves/PS2/?* ]] || stop "The list of files has a line that does not belong there: $path"
        n=$((n + 1)); all=$((all + bytes))
        [ "$(size "$root/$path")" -eq "$bytes" ] || need=$((need + bytes - $(size "$root/$path.part")))
    done < "$list"
    count=$n
    [ "$count" -gt 0 ] || stop "The list of files is empty."
    free=$(df -Pk "$root" | awk 'NR == 2 {print $4}')
    [ "$free" -gt $((need / 1024 + 512000)) ] || stop "Not enough free space: $((need / 1048576 + 500)) MB are needed, $((free / 1024)) MB are free."

    for round in 1 2; do
        n=0; have=0
        while read -r hash bytes path; do
            n=$((n + 1))
            # Saves and settings that are here already are newer than those of the PC: they stay.
            if [[ ( "$path" == saves/* || "$path" == settings.ini ) && -e "$root/$path" ]]; then have=$((have + bytes)); continue; fi
            if [ "$(size "$root/$path")" -ne "$bytes" ] || [ ! -e "$root/$path" ]; then
                printf '%3d %%   file %d of %d   %s%s\n' $((have * 100 / (all + 1))) "$n" "$count" "$path" "$([ "$bytes" -lt 100000000 ] || printf '   (%d MB, please wait)' $((bytes / 1048576)))"
                get_file "$n" "$bytes" "$path" < /dev/null || stop "$path did not arrive. Write again:  bash gta.sh   It goes on from here. If the window on the PC is closed, start it again and write its new lines."
            fi
            have=$((have + bytes))
        done < "$list"
        say "" "Checking every file (SHA-256). This takes about a minute."
        bad=0
        while read -r hash bytes path; do
            [[ "$path" == saves/* || "$path" == settings.ini ]] && continue
            [ "$(sum "$root/$path")" = "$hash" ] || { bad=$((bad + 1)); say "  not the same as on the PC: $path"; rm -f "$root/$path"; }
        done < "$list"
        [ "$bad" -gt 0 ] || break
        [ "$round" = 1 ] && say "" "Fetching once more: $bad."
    done
    [ "$bad" -eq 0 ] || stop "Still not the same as on the PC: $bad. Write again:  bash gta.sh"

    chmod +x "$root/play.sh"
    printf '"%s/play.sh" %%command%%\n' "$root" > "$root/steam-launch-options.txt"
    curl -fsS --connect-timeout 10 -o /dev/null "$BASE/done" 2> /dev/null # the PC can close its door now
    say "" "All $count files are here and the same as on your PC." "" \
        "Now in Steam (desktop mode), once:" \
        "  1. Games (at the top), Add a Non-Steam Game to My Library, Browse. Choose this file:" \
        "       $root/port/gta_sa_native.exe" \
        "  2. Right-click the new entry, Properties, Shortcut (may be called differently). Launch options:" \
        "       $(cat "$root/steam-launch-options.txt")" \
        "  3. Properties, Compatibility: tick \"Force the use of a specific Steam Play compatibility tool\" and choose Proton." \
        "  4. \"Return to Gaming Mode\" on the desktop. The game is in the library under Non-Steam. Press Play." "" \
        "The line of step 2 is also in $root/steam-launch-options.txt"
}
main "$@"
