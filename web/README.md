# J-Machine development environment

Build, compile, and debug Message-Driven C programs for the J-Machine directly in your browser. This static workbench combines a tiling window manager, a browser-persistent filesystem, a Monaco editor, a Message-Driven C language server, and a debugger for Verilator RTL simulations. Inspired by early Lisp machines, it pairs a monochrome desktop, editor modelines, a command listener, and a pathname-based workflow with amber highlights for focus, breakpoints, and changed state.

`compiler.wasm` runs the Lean compiler, while four simulator variants execute sparse SystemVerilog targets for 2, 4, 16, and 512 physical nodes. The 512-node example spans the full `8x8x8` mesh and returns `539` from a remote array sum on node 511. Image transfer uses `*` broadcast records for shared code, keeping images compact while loading the same 1,097,216 machine words on the 512-node example.

## Build and preview

### Prerequisites

Install the following tools before building:

- Verilator 5, Emscripten, Python 3, WABT, and `wasi-sdk`
- Node.js 20 or newer and npm
- A built Lean checkout with the experimental Wasm backend
- A browser that supports WebAssembly exception tags and tail calls

### Build and serve

From the repository root, run:

```sh
export WASI_SDK_PATH=/path/to/wasi-sdk
bazel run //web:build
bazel run //web:serve
```

Open <http://localhost:8000>, or load the 512-node example directly at <http://localhost:8000/?example=mesh512.c>. The build writes `web/dist/`, which any static host can serve if it types `.wasm` files as `application/wasm`. After rebuilding, refresh any open browser tab to load the updated language worker and compiler.

Use URL query parameters to open specific destinations directly:

| Query parameter | Action |
| --- | --- |
| `?file=/home/user/main.c` | Opens a filesystem path |
| `?example=mesh512.c` | Loads a bundled example (legacy URL format remains supported) |
| `?help=build` | Opens the integrated manual to **Project builds** |
| `?help=build%23graph-syntax` | Opens a specific heading in the integrated manual |

The Bazel build installs pinned frontend dependencies with `npm ci`. To iterate on the frontend after building the engines, run `npm --prefix web run build`. Set `NODE=/path/to/node` to override the Node executable in shell scripts; they fall back to `/opt/homebrew/bin/node` if the default binary is too old.

## Lean toolchain repair

`LEAN_WASM_ROOT` defaults to `web/build/lean4-wasm`. The working toolchain uses `feat/wasm-backend` commit `d4b9e8f6b3b2005159e2af26c4e957cf16aab151` with `compiler/lean-wasm-backend.patch`, which adds the backend fixes this workbench requires: erased closure argument slots, persistent closed constants, and correct sharing checks for those constants.

Apply the patch once when preparing that toolchain revision, then rebuild stage 1:

```sh
git -C web/build/lean4-wasm apply "$PWD/web/compiler/lean-wasm-backend.patch"
CCACHE_READONLY=true make -j8 -C web/build/lean4-wasm/build/release/stage1
```

The patch is already applied in the current local worktree. Because it modifies the Lean backend itself, C examples need no workarounds. `EmitBrowser.lean` enables whole-program emission and Wasm tail calls. Before replacing the preview compiler, the build validates and compiles every bundled example, so a failed rebuild preserves the previous working artifact.

## First visit and tutorial

On your first visit, the workbench opens the tutorial layout: the editor, the **Listener**, the **Machine** view (node activity, cycle count, and the value `main` returned), and the **Tutorial** window.

The 17-step tour is organized into five parts — Getting started, Message-Driven C (remote calls, futures, hardware suspension, bulk arrays, and private node memory), Network and debugging, Parallel computing (Mandelbrot, Conway's Life, heat flow, and the 512-node mesh), and Workspace and tools:

- Each step arranges only the windows it explains, runs its action with one click, and checks itself off once the machine reaches the expected state.
- Use the step picker in the **Tutorial** header to jump directly to any part or step, or step through in order with **Next →** and **← Back**.
- Resume from your saved step with **Tutorial** in the header or the `tutorial` listener command.
- Switch to the development layout with **Exit**, or click **Finish** on the last step.
- Click **Run** (or press `F5`) on any open example to compile and run it automatically whenever the active C buffer differs from the loaded program or has changed.
- Open **Examples…** to browse bundled programs with descriptions and node counts.

## Desktop and filesystem

### Header and window tiling

The single-row header holds file actions, **Buffer → Compile & Load** with its node count, **Build** and **Load** for the target selected in **Build**, **Run**/**Restart**, and the **Windows**, **Layout**, **Help**, and **M-x** menus. Each execution toolbar uses a single **Run**/**Pause** toggle, and the **Build** and **Debugger** windows show project and machine status. Feature documentation lives in the in-app manual (**Help**, `F1`); regenerate [docs/manual.md](docs/manual.md) from the same source with `npm --prefix web run docs:render`.

Each tool runs in an independent window. Split positions and visible windows persist across reloads:

- **Move**: Drag a title bar onto the edge of another window.
- **Resize**: Drag dividers, or focus a divider and press arrow keys (`Home` restores an even split).
- **Split**: Click the title-bar arrows to open a tool beside or below the current window.
- **Zoom**: Double-click a title bar, click its square button, or press `Ctrl+Alt+Enter`.
- **Close and reopen**: Closing a window preserves its buffers and machine state; reopen it from **Windows**.
- **Focus**: Press `Ctrl+Alt+Arrows` to focus neighboring windows or `Ctrl+Alt+N/P` to cycle through windows.
- **Presets**: Choose development (which includes the **Build** window), editing, debugging, building, network, graphics, or documentation layouts from **Layout**.

Press `Alt+X` or `Cmd/Ctrl+Shift+P` to open **M-x** and search commands or pathnames. Unavailable actions display the same explanation as their toolbar buttons. **Windows** groups tools by purpose; **Layout** provides presets plus arrangement, focus, and resize actions. Choosers label their action as **Open**, **Load**, **Read**, or **Apply**, with `F1` help for the highlighted item. Visit buffers from **Files**, editor tabs, or **Open** (`Cmd/Ctrl+O`); each open buffer keeps its own undo history and cursor position.

### Virtual filesystem

The browser-persistent filesystem provides three locations:

| Path | Contents |
| --- | --- |
| `/home/user` | Writable files and project directories |
| `/examples` | Bundled, read-only programs; use **Copy** or **Save as** to create an editable file |
| `/build` | Generated images with tagged words and source maps |

Edits save automatically as a recoverable draft in browser storage. **Save** (`Cmd/Ctrl+S`) commits the draft and retains the previous five saved versions; **Versions** recovers any saved version into a new file, and **Save as** (`Cmd/Ctrl+Shift+S`) writes to a new pathname. You can copy, move, and rename files and directories. Trash is recoverable, and **Restore** refuses to overwrite existing paths. Buffers from the earlier console migrate into `/home/user` on first use.

Use **Import** to read local files into the selected directory. Use **Export** to download the selected file—or, with a directory selected, a JSON snapshot of the entire filesystem including drafts, versions, and trash. Because files live in your browser's site storage rather than the host repository, export a snapshot before clearing site data or switching browser profiles. Outdated tabs refuse to overwrite filesystem changes committed by another tab, and earlier filesystem and layout stores migrate into separate versioned stores so older tabs cannot replace the new workspace. **Export** still captures pending edits even if browser storage is full.

### Command listener and presentations

The **Listener** accepts filesystem and machine commands for the virtual filesystem and simulator (it does not execute host shell commands). It keeps command history on `Up`/`Down`, resolves relative pathnames against the current directory, and supports quoted names:

```text
mkdir project
cp /examples/remote_call.c project/main.c
cd project
edit main.c
compile
run
inspect 1
window trace
tile debugging
```

Run `help` to list commands with selectable manual topics, `help topic` or `doc topic` to open a page, and `doc search words` to search the manual.

Listener output contains mouse-selectable presentations:

- **Click** a pathname to visit it, a source location to jump to that line, a node to inspect it, or a build target to open its **Build** entry.
- **`Shift`-click** any presentation to insert its value into the listener, automatically quoting pathnames with spaces.
- **Click an earlier command** to recall it for editing, then press `Return` to run it.
- Press `Alt+Up` from the prompt to select the latest presented value. Navigate presentations with arrow keys, press `Return` to visit, `Shift+Return` to insert, and `Escape` to return to the prompt.

## Project builds

`build.jm` defines a dependency graph using Ninja-style statements. The starter file in `/home/user` defines the main and 512-node images plus an `all` group:

```text
# Paths are relative to this build file. Quote pathnames containing spaces.
build staged.c: copy main.c
build out/main.image: jmc staged.c
  nodes = 2
build all: phony out/main.image
default all
```

### Selecting and running builds

Select the active graph and target in the **Build** window; **Defaults** follows the graph's `default` statement. Both selections persist across reloads. Opening a `.jm` buffer visits the file, and **Use graph** beside its pathname activates it as the project.

- **Build** (`Cmd/Ctrl+B`) opens the **Build** window and builds the selected target.
- **Load** installs the built image into the simulator, opening a chooser when a group contains multiple images.
- **Run** (`F5`) executes the loaded image.
- **Edit graph** visits the selected `.jm` file, and **Guide** opens its manual page.
- From the **Listener**, run `use-build path` to select a graph, `build [target]` to build (omitting `target` uses the target selected in Project or the graph defaults), and `load path.image` to install an image.

### Build rules and caching

The build language supports three built-in rules:

- `jmc`: Compiles one complete C program into an image. Set `nodes` to `2`, `4`, `16`, or `512`.
- `copy`: Copies one file to another.
- `phony`: Groups dependencies under a target name.

Place comments on their own lines. This first build language omits arbitrary shell commands, user-defined rules, and multi-file linking.

Builds traverse dependencies before targets, create output directories automatically, and read current editor drafts as inputs. Missing inputs, duplicate targets, cycles, and output paths that would overwrite user files report errors. Content hashes, rule options, output contents, and the compiler's SHA-256 identity determine when a target can be skipped; persisted build records let unchanged targets skip across reloads. Failed builds preserve earlier successful outputs, and editing an input or graph mid-compilation rejects the stale result. The **Build** window lists each target's inputs, definition, per-target actions, and build reason, while the **Listener** prints build reasons and clickable error locations.

Building produces image files without changing simulator state. **Load** installs an image while keeping your active editor buffer open and tracking its source and upstream dependencies. Editing any tracked input marks the loaded machine stale until you rebuild and reload it.

## Editing and debugging

### Language server and compilation

The language server provides diagnostics, completion, hover, definition, references, and document symbols. Diagnostics come directly from the Lean compiler; navigation and completion use a lexical scope index and do not yet perform full C type analysis. You can also run this LSP 3.17 server over stdio with Content-Length framing using `npm --prefix web run lsp`.

Press `Cmd/Ctrl+Enter` (**Buffer → Compile & Load**) to compile the active C buffer and reset the image. Each example is a complete program—project directories organize files, but `jmc` does not yet link multiple source files. Switching buffers leaves the loaded program intact, and source stops jump back to the loaded program's buffer. Editing that source marks the image stale and disables execution until you recompile or rebuild and reload.

The **Buffer** node selector sets the topology for your next single-file compilation, while project targets use their graph's `nodes` setting; **Debugger** displays the loaded topology and source pathname. Buffer images write to `/build/buffers/<full source pathname>.<nodes>.image`, separate from project targets. Project **Load** verifies the graph, recipe, input contents, and output hash. A failed **Compile & Load** preserves the previous machine for inspection and disables execution until a successful compile or explicit load.

### Stepping, breakpoints, and inspection

| Control | Action |
| --- | --- |
| `F5` / **Run** / **Continue** / **Pause** | Starts at cycle 0 (**Run**), resumes after a stop (**Continue**, disabled once `main` returns), or pauses the mesh (**Pause**, available during long runs) |
| `Shift+F5` / **Restart** | Resets and runs the loaded image |
| **Reset** | Reloads the image without advancing clocks |
| `F10` | Waits for an instruction to retire on the selected node |
| `F11` | Advances to a different source line on the selected node |
| **Cycle** / **+100** | Clocks 1 or 100 cycles unless a stop condition triggers |
| `F9` or editor gutter click | Toggles a source breakpoint |

Each run defaults to a 10,000,000-cycle budget that you can adjust in **Debugger**; click **Continue** to resume longer programs. Explicit stepping stays available for hardware inspection even after `main` returns.

Enter a hexadecimal instruction word address to set an address breakpoint, or add a memory watch to stop when a word changes. The inspector displays all four data registers, all four address registers, the tagged IP, node state, and the main-result mailbox at `0x300`. Handled faults are optional stop points because futures rely on them during normal execution; catastrophes always stop execution.

### Observation model

Source maps are image comments controlled by `CompilerOptions.sourceMap` and do not alter executable words. Snapshot ABI 2 exposes registers and the RTL fetch boundary so breakpoints stop before instruction issue—the core's IP alone advances before retirement and cannot mark that boundary. Pausing stops all simulation clocks rather than gating only processor execution while routers or memory continue. Reading state never clocks the machine. These controls are simulator observations, not a hardware JTAG or scan interface.

## Network debugging and graphical output

The **Routing Geometry**, **Packets**, **Waiting**, **Causal History**, and **Graphical Display** windows share live observations from the debugger. **Routing Geometry** switches automatically to the 3D overview when a narrow window cannot display every slice, and **Graphical Display** switches to a node mosaic whenever multiple nodes draw.

Open these workspaces with **M-x → Layout: network** or **Layout: graphics**. Read [Network debugging and graphical output](docs/network-debugging.md) for packet filters, network breakpoints, trace archives, keyboard navigation, keymaps, the framebuffer convention, and four graphical examples.

Build the graphical examples with `/home/user/build-graphics.jm` without changing your existing project graph. Example updates preserve editable workspace copies.

## Integrated documentation

Press `F1` or click **Help** to open documentation for the focused control or tool. Reopen the reader from **Windows → DOCUMENTATION**, or place it beside the editor and listener with **Layout → documentation**.

The bundled manual covers builds, files, the listener, keyboard control, debugging, routing, packets, futures, archives, graphical output, and example programs—including Conway's Life and Jacobi relaxation of the heat equation, two 16-node programs that exchange tile edges through node 15 and render the full plate as a node mosaic.

- Follow links to other pages, headings, source files, and registered IDE actions.
- Click **Insert** on listener command examples to place a command at the prompt without running it.
- Use **Back** and **Forward** to preserve reading positions, **Home** to return to the index, and Search to match page titles and content.
- Navigate with the keyboard: `Tab` and `Enter` follow links, `Up`/`Down` move through the topic list, `Cmd/Ctrl+F` searches when **Documentation** has focus, `Alt+Left`/`Right` traverses history, and `Escape` leaves search.
- Open documentation topics and Monaco's **Editor commands** from **M-x** (Monaco's default `F1` shortcut now opens contextual help).

## Verification

After building the engines, run the Bazel test suites:

```sh
bazel run //web:test
bazel test //compiler:jmc_test //sim:rtl_conformance_test --test_output=errors
```

Pass `-- mesh512.c` to `bazel run //web:test` to choose the example for the final execution check.

### Test commands and coverage

- **`bazel run //web:test`**: Runs web engine checks covering the minimal array-initializer regression, compiler memory use, LSP framing and recovery, source and instruction stepping, breakpoints, watches, pause, topology validation, all four simulator variants, and execution of every bundled example.
- **`npm --prefix web test`**: Runs Node-based compiler, LSP, debugger, workspace, build, network, keyboard, and graphical-output checks. Filesystem and tiling tests cover drafts, saved revisions, migration, rename, trash recovery, storage failure, and layout restoration. IDE controller tests run against the real compiler and RTL simulator to check buffer switching, source breakpoint ownership, stale compilation, and listener file operations. Build tests check dependency ordering, incremental and persistent caching, compiler changes, stale inputs, failed compilation, and runnable artifacts. Presentation tests verify exact path and node values, command recall, and insertion without execution.
- **`npm --prefix web run test:examples -- mesh512.c`**: Runs only the full 512-node compile-and-execute regression.
- **`npm --prefix web run test:browser`**: Runs Playwright suites in `web/tests/browser/` against `web/dist` to verify browser interaction and layout: the 17-step tutorial, boot, compile and run, the one-row header, the command palette, layouts, listener commands, and diagnostics that name the buffer pathname. It drives your installed Google Chrome by default; to use a downloaded Chromium build instead, run `npx playwright install chromium` and set `PLAYWRIGHT_CHANNEL=chromium`.

## UI modules

- **`site/shell/keys.js`**: Repairs keyboard events arriving with `key` but without `code` or `keyCode` (such as events injected by embedded browsers like the Claude Code preview pane). It re-dispatches each event with `code` and `keyCode` populated and triggers the missing browser default so `Escape` closes dialogs, `Enter` submits the listener, and Monaco bindings such as `Cmd/Ctrl+Z` work reliably.
- **`site/shell/layout.js` and `window-manager.js`**: Model binary splits (`layout.js`) and manage window frames, docking, resizing, focus, zoom, and layout persistence (`window-manager.js`). Each window registers an `id`, `title`, DOM `element`, and optional `onFocus`, `onResize`, and `onHide` hooks. The shell imports no editor, filesystem, or simulator code.
- **`site/core/filesystem.js`**: Owns filesystem transactions and persistence.
- **`site/core/build.js`**: Parses build files, orders targets, and caches built-in actions using an injected compiler function.
- **`site/core/presentations.js`**: Retains typed values for listener selections.
- **`site/core/ide.js`**: Coordinates buffers, compilation, builds, and debugger sessions without depending on the window manager or Monaco.
- **`site/windows/` and `site/app.js`**: Render IDE state (`site/windows/`) and register tools, desktop commands, and layout presets (`site/app.js`), layered above the standalone debugger controller and Wasm runtime.
