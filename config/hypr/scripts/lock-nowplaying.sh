#!/bin/sh
# hyprlock: what's playing (empty when nothing plays)
playerctl metadata --format '♪  {{title}}  ·  {{artist}}' 2>/dev/null | cut -c1-70
