#!/bin/sh
# hyprlock: hint for the bottom border, e.g. "⏎ unlock · 62%"
printf '⏎ unlock  ·  %s' "$("$HOME/.config/hypr/scripts/lock-battery.sh")"
