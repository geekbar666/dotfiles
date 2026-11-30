#!/bin/sh
# yazi as the portal file picker (xdg-desktop-portal-termfilechooser).
# Args: multiple directory save path out debug [TERMCMD...]
multiple="$1"; directory="$2"; save="$3"; path="$4"; out="$5"; debug="$6"
[ "$debug" = 1 ] && set -x
yazi="$HOME/.local/bin/yazi"
term() {  # floating foot window (Hyprland rule: class file-picker); fall back to plain foot if no foot server
  /usr/bin/footclient --app-id=file-picker -W 120x32 "$@" 2>/dev/null || /usr/bin/foot --app-id=file-picker -W 120x32 "$@"
}
if [ "$directory" = 1 ]; then
  term "$yazi" --chooser-file="$out" --cwd-file="$out.1" "$path"
  if [ ! -s "$out" ] && [ -s "$out.1" ]; then cat "$out.1" > "$out"; fi
  rm -f "$out.1"
else
  term "$yazi" --chooser-file="$out" "$path"
fi
