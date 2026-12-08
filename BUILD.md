# Drawer Organizer plugin: build notes

C plugin for SolidCraft (WIT package craft:plugin@0.2.0, world panel-plugin).

Tools: zig (C compiler for wasm32-wasi), wit-bindgen-cli 0.64, wasm-tools.

    wit-bindgen c wit --world panel-plugin --out-dir src/gen
    zig cc -target wasm32-wasi -O2 -s -mexec-model=reactor -Isrc -o build.wasm \
        src/organizer.c src/cJSON.c src/gen/panel_plugin.c src/gen/panel_plugin_component_type.o -Wl,--gc-sections
    wasm-tools component new build.wasm -o pkg/drawer-organizer/drawer-organizer.wasm
    # zip the pkg/drawer-organizer folder and install it from Preferences > Plugins

The panel layout in describe() (organizer.c) must match runtime.ui in plugin.json.
