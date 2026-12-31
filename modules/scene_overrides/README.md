# Apply Overrides

A Godot engine module that moves changes made to an instanced scene (through Editable Children) into
its original scene, like Unity's "Apply to Prefab". The Godot source itself stays unmodified.

## Use

Select an instance and press **Apply Overrides...** at the top of the inspector, or right-click a node in
the scene tree. Check the changes you want and press Apply.

- Each change goes into the scene that owns the node. If a scene in between already sets the same
  property, it goes there, because that value would win.
- The position, rotation and size of the instance itself start unchecked: they would move every instance.
- The open scene and the changed scenes are saved, and their undo history is cleared. To take it back, use
  **Project > Tools > Undo Last Apply Overrides** in the same editor session. The last 20 sets of backups
  are in `.godot/scene_overrides_backup/` in the project.

Not applied, and left where they are: deleted, renamed or reordered nodes, and new signal connections
between existing nodes. Changes that can't be applied are greyed out with the reason: they point to nodes
or connect signals outside the instance, would make a scene contain itself, or belong to an imported file.

## Build and test

It is built together with the MCP server: see the README at the top of this repository. The tests are in
`tests/run_scene_overrides_tests.py`.
