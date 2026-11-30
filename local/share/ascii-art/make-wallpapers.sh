#!/bin/sh
# Rebuild the ASCII-art wallpapers in ~/Pictures/Wallpapers from the paintings here.
# Colour: --match --match-ink --fit-pct 97 = closest to the original (graded 2026-11-30, see vault note).
# Grid: 4x8 cells = exactly 480x135 characters on 1920x1080; the 24px bar covers rows 1-3 (was 6x12 until 2026-11-30).
# name  focus  extra ascii-wall options   (see: ascii-wall --help)
cd "$(dirname "$0")"
while read -r name focus extra; do
  [ -z "$name" ] && continue
  ascii-wall --cell 4x8 --match --match-ink --fit-pct 97 --focus "$focus" $extra "$name.jpg" "$HOME/Pictures/Wallpapers/ascii-$name.png" &
done <<'LIST'
rembrandt-night-watch 0.55 --trim=0.01
leonardo-last-supper 0.6 --trim=0.01
botticelli-birth-of-venus 0.15 --trim=0.01
raphael-school-of-athens 0.15 --trim=0.07
turner-fighting-temeraire 0.55 --trim=0.01
friedrich-moonrise-over-the-sea 0.5 --trim=0.01
gericault-raft-of-the-medusa 0.45 --trim=0.01
delacroix-liberty-leading-the-people 0.35 --trim=0.01
bruegel-hunters-in-the-snow 0.5 --trim=0.01
michelangelo-creation-of-adam 0.5
vermeer-view-of-delft 0.5 --trim=0.01
david-oath-of-the-horatii 0.4 --trim=0.01
caravaggio-supper-at-emmaus 0.4 --trim=0.01
cole-the-oxbow 0.5 --trim=0.01
aivazovsky-ninth-wave 0.5 --trim=0.01
LIST
wait
