#!/usr/bin/env bash
# Builds the Godot editor with the modules in modules/ compiled in: the MCP server and Apply Overrides.
# Usage: ./build.sh [extra scons arguments]
# Environment: GODOT_SRC (engine checkout, default ../godot), JOBS (default: all threads but two)
set -euo pipefail
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
src="${GODOT_SRC:-$here/../godot}"
threads="$(nproc)"
jobs="${JOBS:-$((threads > 3 ? threads - 2 : 1))}"

if [ ! -x "$here/.venv/bin/scons" ]; then
	python3 -m venv "$here/.venv"
	"$here/.venv/bin/pip" install --quiet scons
fi

args=(platform=linuxbsd target=editor "custom_modules=$here/modules")
# Static libstdc++ is a separate package on Fedora; link dynamically when it is missing.
if [ "$(g++ -print-file-name=libstdc++.a)" = "libstdc++.a" ]; then
	args+=(use_static_cpp=no)
fi

cd "$src"
"$here/.venv/bin/scons" "${args[@]}" "-j$jobs" "$@"

# Save the tool list, so that agents see all tools even while no editor is open. This runs the new
# editor for a moment on an empty project, with its own settings.
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/config" "$tmp/data" "$tmp/cache"
GODOT_BIN="$(ls -t "$src"/bin/godot.*.editor.* | head -n 1)" # The new build, not the installed editor.
export GODOT_BIN
export GODOT_MCP_HOME="$tmp/home" XDG_CONFIG_HOME="$tmp/config" XDG_DATA_HOME="$tmp/data" XDG_CACHE_HOME="$tmp/cache"
"$here/godot-mcp" start "$tmp/project" --create --headless > /dev/null
"$here/godot-mcp" tools --json > "$tmp/tools.json"
for file in "$tmp"/home/instances/*.json; do
	pid="$(basename "$file" .json)"
	kill "$pid"
	while kill -0 "$pid" 2> /dev/null; do sleep 0.1; done
done
mv "$tmp/tools.json" "$here/tools.json"
echo "Ready: $(grep -c '^    "name"' "$here/tools.json") tools."
