#!/bin/sh
# make send / make send_vpk: puts a file on the Vita over VitaShell's FTP, then
# checks the Vita really has it (same size), since an upload once said "Sent"
# and left the old eboot.bin there (29 Nov 2026).
# sh tools/send_file.sh <Vita IP> <folder on the Vita> <file>
ip=$1 dir=$2 file=$3
name=$(basename "$file")
curl --fail -sS --ftp-create-dirs -T "$file" "ftp://$ip:1337/$dir/" || exit 1
want=$(wc -c < "$file" | tr -d ' ')
got=$(curl --fail -sS "ftp://$ip:1337/$dir/" | awk -v n="$name" '$NF == n { print $5 }')
if [ "$got" != "$want" ]; then
  echo "NOT SENT: the Vita's $name is ${got:-missing} bytes, the build's $want. Close the game and run it again."
  exit 1
fi
