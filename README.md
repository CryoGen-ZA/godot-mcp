# Cryo's Godot Utils

Custom modules and tools for the Godot editor. The modules are written in C++ and compiled into the
editor. The Godot source next to this folder stays unmodified, so upgrading Godot is just switching to
another version tag.

| Module | What it does |
|---|---|
| [MCP server](modules/mcp/README.md) | Lets AI agents and the shell work with the editor and the running game. `godot-mcp` is its command line. |
| [Apply Overrides](modules/scene_overrides/README.md) | Moves changes made to an instanced scene into its original scene, like Unity's "Apply to Prefab". |

## Build and install

```sh
./build.sh module_mono_enabled=yes   # the editor with C#; leave the argument out for one without
./install.sh                         # put the C# editor in ../bin
```

`build.sh` builds in `../godot`; set `GODOT_SRC` to use another engine checkout. `install.sh` puts the
editor in `../bin/` as `godot`, with its C# files in `GodotSharp/` beside it. The `godot` command, the app
launcher and `godot-mcp` all use that folder. To switch versions by hand, replace both, keeping those
names: they must come from the same build.

## Add a module

Put it in `modules/<name>/` with its own README, and add it to the table above. `build.sh` compiles every
folder in `modules/` that has a `config.py`, a `SCsub` and a `register_types.h`.

## Restore on a new computer

This repo holds only the custom part. The rest is official Godot, unmodified. The two folders must sit
side by side. Last built with Godot `4.8-stable` (commit `6b1d9928daae3867beddb1110a99468b4b09cf34`).

```sh
mkdir Godot && cd Godot
git clone git@github.com:CryoGen-ZA/cryos-godot-utils.git
git clone --branch 4.8-stable https://github.com/godotengine/godot
cd cryos-godot-utils
./build.sh
```

For the editor with C# support, also install the .NET SDK (last built with 10.0.115), then:

```sh
./build.sh module_mono_enabled=yes
cd ../godot
bin/godot.linuxbsd.editor.x86_64.mono --headless --generate-mono-glue modules/mono/glue
mkdir -p ../nuget-local
dotnet nuget add source "$(realpath ../nuget-local)" --name GodotLocal
python3 modules/mono/build_scripts/build_assemblies.py --godot-output-dir=./bin --push-nupkgs-local ../nuget-local
```

Then run `./install.sh` from this folder, and connect your agents again, as described in the README of the
MCP server.

## Upgrade Godot

```sh
cd ../godot
git fetch --tags
git switch --detach 4.9-stable
cd ../cryos-godot-utils
./build.sh && python3 tests/run_tests.py && python3 tests/run_scene_overrides_tests.py
```

For the C# editor, use the commands above and finish with `./install.sh`.

Godot's internal C++ API can change between minor versions. If the build fails, the fixes belong in
`modules/`, not in the Godot source. The tests show whether everything still works.

## Good to know

- Tested on Linux only. This build uses X11 (through XWayland on a Wayland desktop), because the Wayland
  build tools were not installed. For native Wayland: `sudo dnf install wayland-devel`, then rebuild.
- The editor binary is made for this computer. It is not meant to be copied to others.
