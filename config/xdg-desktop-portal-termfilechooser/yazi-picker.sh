#!/bin/sh
# yazi as the portal file picker (xdg-desktop-portal-termfilechooser).
# Args: multiple directory save path out debug [TERMCMD...]
multiple="$1"; directory="$2"; save="$3"; path="$4"; out="$5"; debug="$6"
[ "$debug" = 1 ] && set -x
yazi="$HOME/.local/bin/yazi"
term() {  # floating foot window (Hyprland rule: class file-picker); plain foot only if no foot server socket
  # (don't use `footclient || foot`: closing the window with Super+C makes footclient exit non-zero,
  #  which used to open a second picker)
  rt="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
  if [ -S "$rt/foot.sock" ] || [ -S "$rt/foot-${WAYLAND_DISPLAY:-wayland-0}.sock" ]; then
    "$HOME/.local/bin/footclient" --app-id=file-picker -W 120x32 "$@"
  else
    /usr/bin/foot --app-id=file-picker -W 120x32 "$@"
  fi
}
# YAZI_PICK_* turn on the clickable Open / Choose this folder / Save here buttons (~/.config/yazi/init.lua)
if [ "$directory" = 1 ]; then mode=dir; elif [ "$save" = 1 ]; then mode=save; else mode=file; fi
if [ "$directory" = 1 ]; then
  term env "YAZI_PICK_MODE=$mode" "YAZI_PICK_OUT=$out" "YAZI_PICK_SAVE=$path" "$yazi" --chooser-file="$out" --cwd-file="$out.1" "$path"
  if [ ! -s "$out" ] && [ -s "$out.1" ]; then cat "$out.1" > "$out"; fi
  rm -f "$out.1"
else
  term env "YAZI_PICK_MODE=$mode" "YAZI_PICK_OUT=$out" "YAZI_PICK_SAVE=$path" "$yazi" --chooser-file="$out" "$path"
fi
