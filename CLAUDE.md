# Drawer Organizer — notes for Claude

SolidCraft panel plugin in C that lays out parametric, grid-based tool bins in a drawer.

## Stack
- WIT package `craft:plugin@0.2.0`, world `panel-plugin`, C bindings from wit-bindgen 0.64
  (`src/gen/` is generated — not committed; see BUILD.md).
- Built with `zig cc -target wasm32-wasi` + `wasm-tools component new`.
- Capabilities: `commands@0.2`, `ui@0.1`, `storage@0.1`, `forms@0.1`.
- Host source, WIT and `docs/plugins.md`: github.com/tangency-labs/solidcraft.

## How it works
- The layout (drawer, grid, clearances, bin list) lives in the design via `storage.get/set`.
- Every change regenerates all geometry inside one timeline folder, "Drawer Organizer"
  (one undo step; the design rebuilds without the plugin installed).
- Docked panel: toolbar (Drawer settings, Add bin, Edit bin, Remove bin, Auto-arrange, Clear all,
  Refresh), summary, bin table. Editing is done in host dialogs (`forms.open`) with live preview:
  `setup` (drawer settings) and `bin`.
- Features: clearance, separate wall/base thickness, optional scoop chamfer, auto-reflow of other
  bins when one is resized, auto-arrange packing, red free-cell tiles, grid sketch with 0-based
  column/row labels, filament grams/metres/cost per bin and in total, dialogs follow design units.
- Panel shows inside (cavity) dimensions: In W / In D per bin and Inside height in the summary.

## Bin geometry (rebuild order matters)
1. Bin block (`solid.box`), then pocket (`solid.box` cut with `targets`).
2. Pocket (inside) corner fillets, radius `ri`.
3. Outside corner fillets, radius `r`.
4. Scoop chamfers on the pocket floor edges.

Corner rules (verified in SolidCraft):
- `r` = corner radius capped at half the bin's short side − 0.1 (any setting works).
- `ri` = `r − wall`, so the wall stays even. An outside fillet over ~3.4 × wall breaks through a
  sharp pocket corner, so the inside fillet must come first.
- A scoop chamfer can't go round an inside corner tighter than itself: with a scoop, `ri` is 0
  (sharp) when `r ≤ 3 × wall`, else `scoop + 0.5`; `ri` capped at half the pocket's short side
  − 0.1; the scoop is then capped at `ri − 0.5` ("scoop limited to …").
- Features are shared across bins: one per distinct scoop, `r` and `ri`.

## Lessons learned (don't repeat these)
- Entry names: lowercase, digits, dashes only (no underscores).
- `deadline_ms` max 30000; default host-call budget 256 per run — share features across bins
  (the code budgets 240 and refuses a rebuild that would exceed it).
- Size fields (length/width/height/thickness/radius/distance) must be sent as `"N mm"` strings —
  bare numbers are read in the design's units. Points/picks are mm.
- `document.inspect` takes measure/bodies/timeline/sketch_counts (no "sketches").
- Panels don't scroll: keep the panel short; do editing in `forms.open` dialogs.
- Panel number fields show whatever the plugin last sent — always echo the value back.
- `solid.shell` is single-body; pockets are a box cut with `targets`.
- `solid.box` has no corner-radius option; `solid.combine` takes one target per call.
- Dialog "unit" is a label only; the plugin converts via a "units" choice + `x-solidcraft-unit-from`.
- Dialog fields can't be computed/read-only (only a file-aware options hook can update them).
- MCP `batch` can't contain plugin calls; send them one at a time. Geometry experiments are
  safe as `batch` with `dry_run: true`.
- The panel layout in `describe()` (organizer.c) must match `runtime.ui` in plugin.json.
- Bump `version` in plugin.json for every release.
