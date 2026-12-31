#!/usr/bin/env bash
# Puts the built editor in ../bin, where the godot command, the app launcher and godot-mcp find it.
# Usage: ./install.sh, after ./build.sh module_mono_enabled=yes
# Environment: GODOT_SRC (engine checkout, default ../godot)
set -euo pipefail
apps="$(dirname "$(dirname "$(readlink -f "$0")")")"
src="${GODOT_SRC:-$apps/godot}/bin"
binary="$src/godot.linuxbsd.editor.x86_64.mono"
[ -x "$binary" ] && [ -d "$src/GodotSharp" ] || { echo "No .NET editor in $src. Run ./build.sh module_mono_enabled=yes first." >&2; exit 1; }

mkdir -p "$apps/bin"
rm -rf "$apps/bin/.new"
mkdir "$apps/bin/.new"
cp -a --reflink=auto "$src/GodotSharp" "$apps/bin/.new/GodotSharp"
cp -a --reflink=auto "$binary" "$apps/bin/.new/godot"
# Only replace the current editor once everything has been copied.
rm -rf "$apps/bin/GodotSharp"
mv "$apps/bin/.new/GodotSharp" "$apps/bin/GodotSharp"
mv -f "$apps/bin/.new/godot" "$apps/bin/godot"
rmdir "$apps/bin/.new"
echo "Installed $("$apps/bin/godot" --version) in $apps/bin"
