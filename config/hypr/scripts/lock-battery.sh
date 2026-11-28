#!/bin/sh
# hyprlock: battery %, with a bolt while charging. Uses the first battery found (BAT0, BAT1, …); prints nothing on desktops.
for b in /sys/class/power_supply/BAT*; do
    [ -r "$b/capacity" ] || continue
    c=$(cat "$b/capacity"); s=$(cat "$b/status" 2>/dev/null)
    if [ "$s" = Charging ]; then printf '\357\203\247 %s%%' "$c"; else printf '%s%%' "$c"; fi
    exit 0
done
