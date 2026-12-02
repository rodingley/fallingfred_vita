#!/bin/sh
# make log: the game's log (and the one before it), crash dumps, the
# screenshots taken since the last time and today's videos, from the Vita over VitaShell's FTP
# (press SELECT in VitaShell first). Each screenshot and crash dump is deleted
# from the Vita once it is safely in build/.
# usage: fetch_log.sh <Vita IP> <build folder>
ip="$1"
out="$2"
base="ftp://$ip:1337"

# VitaShell's FTP only runs while VitaShell is on screen: a transfer that
# stalls (the game or the home screen opened) is given up after 20 seconds,
# instead of waiting for ever. (VitaShell can take a few seconds to answer
# each new connection, so the wait to connect is generous.)
curl() { command curl --connect-timeout 30 --speed-limit 1 --speed-time 20 "$@"; }

curl --fail -sS -o "$out/log.txt.part" "$base/ux0:/data/fallingfred/log.txt" && mv "$out/log.txt.part" "$out/log.txt" || {
    rm -f "$out/log.txt.part"
    echo "Couldn't get the log from the Vita at $ip. Close the game, open VitaShell, press SELECT,"
    echo "and keep VitaShell on screen while make log runs."
    exit 1
}
echo "Log: build/log.txt"
# the session before it (the game keeps it as log_prev.txt): after a crash and
# a second opening of the game, the crash's log is that one
if curl --fail -sS -o "$out/log_prev.txt.part" "$base/ux0:/data/fallingfred/log_prev.txt" 2>/dev/null; then
    mv "$out/log_prev.txt.part" "$out/log_prev.txt"
    echo "Previous log: build/log_prev.txt"
else
    rm -f "$out/log_prev.txt.part"
fi

# What is on the Vita, so missing or old files show up.
{
    echo "ux0:data/fallingfred"
    curl -sS "$base/ux0:/data/fallingfred/"
    echo "ux0:data/fallingfred/lib"
    curl -sS "$base/ux0:/data/fallingfred/lib/"
    echo "ux0:app/FRED00001"
    curl -sS "$base/ux0:/app/FRED00001/"
    echo "ur0:data (libshacccg.suprx)"
    curl -sS "$base/ur0:/data/" | grep -i shacccg
    echo "ur0:tai/config.txt"
    curl -sS "$base/ur0:/tai/config.txt"
    echo "ux0:video"
    curl -sS "$base/ux0:/video/"
} | tr -d '\r' > "$out/vita_files.txt"

# A folder's entries of one kind (- files, d folders), one a line, whole names
# (they can have spaces: VitaShell lists 8 fields before the name).
names() { curl --fail -sS "$1" | tr -d '\r' | awk -v want="$2" 'substr($1, 1, 1) == want { for (i = 0; i < 8; i++) sub(/^[^ ]+ +/, ""); print }'; }
url() { printf '%s' "$1" | sed 's/ /%20/g'; } # a name in an FTP address

# Crash dumps (ux0:data/*.psp2dmp): brought back, then deleted from the Vita.
mkdir -p "$out/crash"
names "$base/ux0:/data/" - | grep '\.psp2dmp$' > "$out/.list"
while IFS= read -r file; do
    if curl --fail -sS -o "$out/crash/$file" "$base/ux0:/data/$(url "$file")" && [ -s "$out/crash/$file" ]; then
        curl --fail -sS -o /dev/null -Q "DELE /ux0:/data/$file" "$base/" || echo "Couldn't delete $file from the Vita"
        echo "Crash dump: build/crash/$file"
    fi
done < "$out/.list"

# Screenshots are in ux0:picture/SCREENSHOT/<folder>/. The game names its own
# after itself ("Falling Fred..."): all of those are brought back. Others (the
# home screen, LiveArea) are named <date>-<time>, which sort by when they were
# taken: those since the last time (the first time, the last 3 hours').
# Each one is deleted from the Vita once it is safely in build/screenshots.
shots="$out/screenshots"
mkdir -p "$shots"
last=$(cat "$shots/.last" 2>/dev/null)
case "$last" in 2*) ;; *) last=$(date -v-3H +%Y-%m-%d-%H%M%S) ;; esac
newest="$last"
count=0
failed=""
: > "$out/.list"
names "$base/ux0:/picture/SCREENSHOT/" d > "$out/.dirs"
while IFS= read -r dir; do
    names "$base/ux0:/picture/SCREENSHOT/$(url "$dir")/" - | sed "s|^|$dir/|" >> "$out/.list"
done < "$out/.dirs"
while IFS= read -r path; do
    dir="${path%%/*}"
    file="${path#*/}"
    stamp="${file%.*}"
    case "$file" in
    "Falling Fred"*) dest="$(date +%Y-%m-%d-%H%M%S)-$count $file" ;;
    # the 0.1 test build named them "F" (a bug: a UTF-32 title)
    F.*|"F "*|F_*|"F("*) dest="$(date +%Y-%m-%d-%H%M%S)-$count $file" ;;
    [0-9]*) expr "$stamp" \> "$last" > /dev/null || continue; dest="$file" ;;
    *) continue ;;
    esac
    if curl --fail -sS -o "$shots/$dest" "$base/ux0:/picture/SCREENSHOT/$(url "$dir")/$(url "$file")" && [ -s "$shots/$dest" ]; then
        count=$((count + 1))
        curl --fail -sS -o /dev/null -Q "DELE /ux0:/picture/SCREENSHOT/$dir/$file" "$base/" ||
            echo "Couldn't delete $file from the Vita"
        case "$file" in [0-9]*) if expr "$stamp" \> "$newest" > /dev/null; then newest="$stamp"; fi ;; esac
    else
        rm -f "$shots/$dest"
        failed="$failed|$file"
    fi
done < "$out/.list"
rm -f "$out/.list" "$out/.dirs"
if [ -n "$failed" ]; then
    echo "Couldn't bring back: ${failed#|} (still on the Vita; make log tries again)"
    newest="$last"
fi
echo "$newest" > "$shots/.last"

# Videos (the replay's Export saves into ux0:video): today's MP4s are copied
# into build/videos (once each), so they can be checked. Nothing is deleted.
vids="$out/videos"
mkdir -p "$vids"
# every folder (a folder's date doesn't change when a clip is added to it),
# and today's files
today_files() { curl --fail -sS "$1" | tr -d '\r' | awk -v mon="$(date +%b)" -v day="$(date +%e | tr -d ' ')" \
    '($1 ~ /^d/ && $NF != "." && $NF != "..") || ($6 == mon && $7 + 0 == day + 0) { print $1 " " $NF }'; }
vcount=0
fetch_videos() { # $1: folder on the Vita, like ux0:/video/ or ux0:/video/name/
    today_files "$base/$1" | while read -r kind file; do
        case "$kind" in
        d*) fetch_videos "$1$file/" ;;
        *)
            case "$file" in *.mp4|*.MP4) ;; *) continue ;; esac
            [ -s "$vids/$file" ] && continue
            if curl --fail -sS -o "$vids/$file" "$base/$1$file" && [ -s "$vids/$file" ]; then
                echo "Video: build/videos/$file"
            else
                rm -f "$vids/$file"
            fi ;;
        esac
    done
}
fetch_videos "ux0:/video/"

# Files on the Vita to delete, one path a line (ux0:..., ur0:...), listed in
# build/vita_delete.txt: deleted, then the list is emptied.
if [ -s "$out/vita_delete.txt" ]; then
    while IFS= read -r path; do
        [ -n "$path" ] || continue
        dev="${path%%:*}"
        rest="${path#*:}"
        if curl --fail -sS -o /dev/null -Q "DELE /$dev:/${rest#/}" "$base/"; then
            echo "Deleted $path from the Vita"
        else
            echo "Couldn't delete $path"
        fi
    done < "$out/vita_delete.txt"
    : > "$out/vita_delete.txt"
fi
echo "$count new screenshot(s) in build/screenshots (deleted from the Vita)"
