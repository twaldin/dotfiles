#!/bin/sh
# Builds waybar-popup.c into ~/.local/bin/waybar-popup (or the path given as $1).
# Needs gtk4, gtk4-layer-shell, gcc and pkgconf.
set -eu
src=$(dirname "$0")/waybar-popup.c
out=${1:-"$HOME/.local/bin/waybar-popup"}
mkdir -p "$(dirname "$out")"
# shellcheck disable=SC2046 # pkg-config output must word-split into flags
cc -O2 -Wall -Wextra -Werror -o "$out.tmp" "$src" $(pkg-config --cflags --libs gtk4 gtk4-layer-shell-0)
mv -f "$out.tmp" "$out"
