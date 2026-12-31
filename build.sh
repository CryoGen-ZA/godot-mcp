#!/usr/bin/env bash
# Builds the C# Godot editor with the modules in modules/ compiled in, and installs it with install.sh.
# Usage: ./build.sh [extra scons arguments]; module_mono_enabled=no builds one without C#, not installed.
# Environment: GODOT_SRC (engine checkout, default ../godot), JOBS (default: all threads but two)
set -euo pipefail
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
src="$(realpath "${GODOT_SRC:-$here/../godot}")"
mono=yes
case " $* " in *" module_mono_enabled=no "*) mono=no ;; esac
threads="$(nproc)"
jobs="${JOBS:-$((threads > 3 ? threads - 2 : 1))}"

if [ ! -x "$here/.venv/bin/scons" ]; then
	python3 -m venv "$here/.venv"
	"$here/.venv/bin/pip" install --quiet scons
fi

# Without it, scons would quietly build an editor that only runs through XWayland.
command -v wayland-scanner > /dev/null || { echo "Install the Wayland build tools first: sudo dnf install wayland-devel" >&2; exit 1; }

args=(platform=linuxbsd target=editor module_mono_enabled=yes "custom_modules=$here/modules")
# Static libstdc++ is a separate package on Fedora; link dynamically when it is missing.
if [ "$(g++ -print-file-name=libstdc++.a)" = "libstdc++.a" ]; then
	args+=(use_static_cpp=no)
fi

cd "$src"
"$here/.venv/bin/scons" "${args[@]}" "-j$jobs" "$@"

# The C# files must match the engine version, so they are made again when the checkout changes.
if [ "$mono" = yes ]; then
	commit="$(git rev-parse HEAD)"
	stamp="$src/bin/.csharp_commit"
	if [ ! -d "$src/bin/GodotSharp" ] || [ "$(cat "$stamp" 2> /dev/null || true)" != "$commit" ]; then
		bin/godot.linuxbsd.editor.x86_64.mono --headless --generate-mono-glue modules/mono/glue
		mkdir -p "$here/../nuget-local"
		python3 modules/mono/build_scripts/build_assemblies.py --godot-output-dir=./bin --push-nupkgs-local "$here/../nuget-local"
		echo "$commit" > "$stamp"
	fi
fi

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

if [ "$mono" = yes ]; then
	GODOT_SRC="$src" "$here/install.sh"
fi
