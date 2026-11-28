#!/bin/sh
# hyprlock status line: "Friday, November 27  2:15 PM  ·  <user>@<host>"
printf '%s  %s  ·  %s@%s' "$(date +'%A, %B %-d')" "$(date +'%-I:%M %p')" "$USER" "$(hostname)"
