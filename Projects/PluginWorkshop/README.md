# Plugin Workshop

Open `PluginWorkshop.zproject` in Zamin Editor. The project has no game module: everything that moves comes from its two
plugins in `Plugins/` (built with the engine; see [Plugins](../../docs/Plugins.md)).

- **Spinner** (`Plugins/Spinner`, editor and game): the component **Spin** (Speed, Axis, Enabled), a system that turns
  every entity with a Spin while the game runs, and the graph functions `SpinnerMath.TurnsToDegrees` /
  `SpinnerMath.SpinnerCount`. Press Play: the three coloured cubes of `Scenes/Spinners.zscene` turn; the grey one has no
  Spin.
- **SpinnerTools** (`Plugins/SpinnerTools`, editor only, depends on Spinner): the **Spinners** panel (Plugins menu), the
  menu item **Plugins > Spinner > Double all speeds**, and an importer for GIMP palettes (`.gpl`): import
  `Plugins/SpinnerTools/Data/Workshop.gpl` from the Plugins window (or drop a `.gpl` file onto the editor) and every
  colour becomes a material in `Assets/Imported/Workshop/`.

Open **Window > Plugins** to unload, reload, disable or enable them without restarting. Unloading Spinner while the
scene uses Spin asks whether to keep the data (the cubes keep their Spin values, shown as unbound) or strip it (one undo
step). An export (**File > Build game**) bundles Spinner only: SpinnerTools is an editor plugin.
