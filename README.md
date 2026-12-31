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
./build.sh
```

This builds the C# editor in `../godot` and installs it in `Applications/GodotBinaries/`, next to the `Godot`
folder that holds this repository: `godot` is the editor and `GodotSharp/` its C# files. The `godot` command,
the app launcher and `godot-mcp` all use that folder. To switch versions by hand, replace both, keeping those
names: they must come from the same build.

Close the editor before the build finishes. If it was still open, close it and run `./install.sh`, which only
does the last step. Set `GODOT_SRC` to use another engine checkout, for both scripts.

## Add a module

Put it in `modules/<name>/` with its own README, and add it to the table above. `build.sh` compiles every
folder in `modules/` that has a `config.py`, a `SCsub` and a `register_types.h`.

## Restore on a new computer

This repo holds only the custom part. The rest is official Godot, unmodified. The two folders must sit
side by side. Last built with Godot `4.8-stable` (commit `6b1d9928daae3867beddb1110a99468b4b09cf34`).

Install the .NET SDK (last built with 10.0.115) and `wayland-devel`, then:

```sh
mkdir -p ~/Applications/Godot/nuget-local && cd ~/Applications/Godot
dotnet nuget add source "$PWD/nuget-local" --name GodotLocal
git clone git@github.com:CryoGen-ZA/cryos-godot-utils.git
git clone --branch 4.8-stable https://github.com/godotengine/godot
cd cryos-godot-utils
./build.sh
```

Then connect your agents again, as described in the README of the MCP server.

## Upgrade Godot

```sh
cd ../godot
git fetch --tags
git switch --detach 4.9-stable
cd ../cryos-godot-utils
./build.sh && python3 tests/run_tests.py && python3 tests/run_scene_overrides_tests.py
```

Godot's internal C++ API can change between minor versions. If the build fails, the fixes belong in
`modules/`, not in the Godot source. The tests show whether everything still works.

## Good to know

- Tested on Linux only. The editor supports Wayland and X11. To run it natively on Wayland, turn on
  **Run > Platforms > Linuxbsd > Prefer Wayland** in the Editor Settings (with Advanced Settings on).
- If one of several screens has a fractional scale, such as 120%, the automatic editor scale on Wayland becomes
  200% on all of them. Set **Interface > Editor > Appearance > Display Scale** to a fixed value instead.
- The editor binary is made for this computer. It is not meant to be copied to others.
