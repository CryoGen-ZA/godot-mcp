#!/usr/bin/env bash
# Puts the built editor in Applications/GodotBinaries, where the godot command, the app launcher and
# godot-mcp find it. build.sh runs this after each C# build.
# Environment: GODOT_SRC (engine checkout, default ../godot)
set -euo pipefail
apps="$(dirname "$(dirname "$(readlink -f "$0")")")"
src="${GODOT_SRC:-$apps/godot}/bin"
target="$(dirname "$apps")/GodotBinaries"
binary="$src/godot.linuxbsd.editor.x86_64.mono"
[ -x "$binary" ] && [ -d "$src/GodotSharp" ] || { echo "No .NET editor in $src. Run ./build.sh first." >&2; exit 1; }
for exe in /proc/[0-9]*/exe; do
	if [ "$(readlink "$exe" 2> /dev/null || true)" = "$target/godot" ]; then
		echo "The Godot editor or a game is running from $target. Close it, then run ./install.sh." >&2
		exit 1
	fi
done

rm -rf "$target/.new"
mkdir -p "$target/.new"
cp -a --reflink=auto "$src/GodotSharp" "$target/.new/GodotSharp"
cp -a --reflink=auto "$binary" "$target/.new/godot"
# Only replace the current editor once everything has been copied.
rm -rf "$target/GodotSharp"
mv "$target/.new/GodotSharp" "$target/GodotSharp"
mv -f "$target/.new/godot" "$target/godot"
rmdir "$target/.new"
echo "Installed $("$target/godot" --version) in $target"
