// The guided tour. Each step introduces one idea in plain language, arranges
// only the windows you need, performs its action with one click, and checks
// when the machine reaches the expected state.
import { leaf, split } from '../shell/layout.js';

const editing = () => split('y', .68, leaf('editor'), leaf('listener'));
const stage = (main, side, ratio = .6) => split('x', ratio, main, split('y', .5, leaf('tutorial'), side));

const settled = ide => new Promise(resolve => {
  if (!ide.debug?.running) return resolve();
  const off = ide.on('state', () => { if (!ide.debug?.running) { off(); resolve(); } });
});

// Opens a buffer and runs it: compiles when it is not the loaded program,
// restarts a finished image, and otherwise continues. Execution is not
// awaited; the step's done check follows the machine instead.
async function runFile(ide, path, nodes) {
  if (ide.debug?.running) { ide.pause(); await settled(ide); }
  ide.openFile(path, { focus: false });
  if (nodes) ide.setNodes(nodes);
  if (ide.compiledPath !== path || ide.stale) { await ide.compile(path); if (ide.loadFailure) return; }
  else if (ide.debug?.completed) ide.reset();
  ide.perform(() => ide.execute());
}

async function selectFirstPacket(ide) {
  if (ide.debug?.running) { ide.pause(); await settled(ide); }
  const path = '/examples/remote_call.c';
  if (ide.compiledPath !== path || !ide.network?.packets.size) {
    ide.openFile(path, { focus: false });
    ide.setNodes(2);
    if (ide.compiledPath !== path || ide.stale) {
      await ide.compile(path);
      if (ide.loadFailure) return;
    } else if (ide.debug?.completed) {
      ide.reset();
    }
    await ide.execute();
  }
  const first = [...(ide.network?.packets.keys() ?? [])][0];
  if (first == null) throw new Error('No packets were recorded.');
  ide.selectNetworkPacket(first);
}

const resultIs = (ide, path, value) => ide.compiledPath === path && !!ide.debug?.completed && (ide.simulator.peek(0, 0x300) & 0xffffffffn) === value;
const finished = (ide, path) => ide.compiledPath === path && !!ide.debug?.completed;
// A cycle-accurate model of sixteen nodes advances a few generations a
// minute in a browser, so a step is done once the picture has visibly
// evolved; the program keeps running until the next step pauses it.
const evolved = (ide, path, cycles) => ide.compiledPath === path && (!!ide.debug?.completed || (ide.debug?.snapshot?.cycle ?? 0n) > cycles);

export const STEPS = [
  // ── Part 1: Getting started ────────────────────────────────────────────────
  {
    id: 'run',
    part: 'Part 1: Getting started',
    title: 'Run your first program',
    text: `
Welcome to the J-Machine — a parallel computer made of many tiny processors ("nodes") wired in a grid. Instead of sharing one big pool of RAM, each node has its own memory and talks to neighbors with short messages.

This browser tab runs a cycle-accurate hardware model of that machine alongside a real C compiler. Everything is already compiled and ready on a two-node machine.

## What to watch
- EDITOR shows \`main.c\`, a recursive \`factorial(6)\` program.
- MACHINE lights up node 0 while it computes; node 1 stays idle in its background loop.
- LISTENER below the editor logs each event and also works as a command prompt.

## Try it
Click Run main.c below (or press \`F5\`). Watch the main result turn amber at \`INT(720)\`.
`,
    action: {
      label: 'Run main.c',
      run: ide => {
        const path = '/home/user/main.c';
        ide.openFile(path, { focus: false });
        const source = ide.text(path);
        if (source.includes('factorial(5)')) {
          const restored = source.replace('factorial(5)', 'factorial(6)');
          ide.editor.syncSource(path, restored);
          ide.edited(path, restored);
        }
        return runFile(ide, path, 2);
      },
    },
    done: ide => resultIs(ide, '/home/user/main.c', 720n),
    layout: () => stage(editing(), leaf('machine')),
  },
  {
    id: 'edit',
    part: 'Part 1: Getting started',
    title: 'Edit and re-run',
    text: `
Whenever you edit a file, the loaded machine image is marked stale so you never accidentally run old code. Clicking Run (or pressing \`F5\`) automatically recompiles and runs the updated source.

## Helpful shortcuts
- \`F5\` compiles if needed and runs.
- \`Cmd/Ctrl+Enter\` compiles and loads without starting execution.
- \`Cmd/Ctrl+S\` saves your file and keeps the previous five versions.

## Try it
Click Change 6 to 5 and run. Watch the main result update to \`INT(120)\`. If you introduce a syntax error, diagnostics appear inline in the editor and in the status bar — see [Editing code](doc:editor).
`,
    action: {
      label: 'Change 6 to 5 and run',
      run: ide => {
        const path = '/home/user/main.c';
        ide.openFile(path, { focus: false });
        const text = ide.text(path).replace('factorial(6)', 'factorial(5)');
        if (text !== ide.text(path)) {
          ide.editor.syncSource(path, text);
          ide.edited(path, text);
        }
        return runFile(ide, path, 2);
      },
    },
    done: ide => resultIs(ide, '/home/user/main.c', 120n),
    layout: () => stage(editing(), leaf('machine')),
  },
  {
    id: 'debug',
    part: 'Part 1: Getting started',
    title: 'Pause, break, and step',
    text: `
You can pause the machine at any C line to inspect the hardware registers before that line executes. Every J-Machine word carries a 4-bit type tag (such as \`INT\` or \`ADDR\`) alongside its 32-bit value — see [Tagged words](doc:words).

## What to watch
- Click the editor gutter (or press \`F9\`) to toggle a breakpoint on a line.
- DEBUGGER shows the stop reason, instruction pointer (\`IP\`), four data registers (\`R0\`–\`R3\`), and four address registers (\`A0\`–\`A3\`).
- Amber highlights every value that changed on the last step.

## Try it
Click Break on line 6 and run to pause at the recursive call. Then try \`F10\` (step one hardware instruction), \`F11\` (step to the next C line), or \`F5\` (continue). Read more in [The debugger](doc:debugger).
`,
    action: {
      label: 'Break on line 6 and run',
      run: async ide => {
        const path = '/home/user/main.c';
        if (ide.debug?.running) { ide.pause(); await settled(ide); }
        ide.openFile(path, { focus: false });
        if (!ide.breakpoints(path).some(bp => bp.line === 6)) ide.toggleBreakpoint(6);
        if (ide.compiledPath !== path || ide.stale) {
          await ide.compile(path);
          if (ide.loadFailure) return;
        } else {
          ide.reset();
        }
        ide.perform(() => ide.execute());
      },
    },
    done: ide => ide.compiledPath === '/home/user/main.c' && ide.debug?.stopReason.type === 'breakpoint',
    layout: () => split('x', .6, editing(), split('y', .4, leaf('tutorial'), leaf('debugger'))),
  },

  // ── Part 2: Message-Driven C ───────────────────────────────────────────────
  {
    id: 'remote',
    part: 'Part 2: Message-Driven C',
    title: 'Call a function on another node',
    text: `
Message-Driven C extends standard C with one syntax: add \`@node\` after a function call to run that function on another processor. Inside any function, \`computer()\` returns the rank of the node running it.

- A \`void\` call like \`record(40)@1;\` sends a one-way message — the caller keeps running right away.
- A value-returning call like \`remote_add(20, 22)@1\` sends a message and hands back a future (a placeholder that fills in when the reply arrives).

## What to watch
- Node 0 calls \`record(40)@1\`, then asks node 1 for \`remote_add(20, 22)@1\` (\`20 + 22 + 1 * 100 = 142\`).
- ROUTING GEOMETRY draws the two-node mesh; click either node to inspect it.

## Try it
Click Run remote_call.c and watch \`INT(142)\` return to node 0.
`,
    action: { label: 'Run remote_call.c', run: ide => runFile(ide, '/examples/remote_call.c', 2) },
    done: ide => resultIs(ide, '/examples/remote_call.c', 142n),
    layout: () => stage(editing(), split('y', .5, leaf('machine'), leaf('geometry'))),
  },
  {
    id: 'futures',
    part: 'Part 2: Message-Driven C',
    title: 'Overlap work with futures',
    text: `
In ordinary RPC, calling a remote function forces you to stop and wait before making the next call. On the J-Machine, assigning a remote call to a variable starts the work immediately and returns a \`FUT\` (future) placeholder.

## What to watch
- In \`futures.c\`, node 0 issues \`first = delayed_add(10)@1\` and \`second = delayed_add(20)@1\` back to back.
- Both messages enter the network before node 0 waits for either answer.
- Node 0 blocks only when it reaches \`return first + second;\`, producing \`11 + 21 = INT(32)\`.

## Try it
Click Run futures.c and look at PACKETS to see both calls leave node 0 before the replies come back. Read more in [Waiting and futures](doc:waiting).
`,
    action: { label: 'Run futures.c', run: ide => runFile(ide, '/examples/futures.c', 2) },
    done: ide => resultIs(ide, '/examples/futures.c', 32n),
    layout: () => stage(editing(), split('y', .5, leaf('machine'), leaf('packets'))),
  },
  {
    id: 'suspension',
    part: 'Part 2: Message-Driven C',
    title: 'Automatic hardware suspension',
    text: `
What happens when a message handler tries to read a future whose reply has not arrived yet? The J-Machine hardware handles it automatically instead of wasting cycles in a spin loop.

- In \`suspension.c\`, node 0 calls \`middle(40)@1\`, which calls \`leaf(40)@0\`.
- When \`middle\` reads \`result\` too early, the tagged \`FUT\` word triggers a hardware \`FUT\` fault.
- The runtime parks \`middle\` with the \`SUSPEND\` instruction so node 1 can run other messages, then wakes \`middle\` automatically as soon as node 0's reply resolves the future.

## What to watch
- WAITING records the future wait and resolution on the selected node.
- Node 0 receives \`40 + 0 + 1 = INT(41)\` without any manual callbacks or thread libraries.

## Try it
Click Run suspension.c to watch a cross-node future suspend and wake cleanly.
`,
    action: { label: 'Run suspension.c', run: ide => runFile(ide, '/examples/suspension.c', 2) },
    done: ide => resultIs(ide, '/examples/suspension.c', 41n),
    layout: () => stage(editing(), split('y', .5, leaf('machine'), leaf('waiting'))),
  },
  {
    id: 'bulk',
    part: 'Part 2: Message-Driven C',
    title: 'Send an array across nodes',
    text: `
Because each node has private memory, a raw pointer from node 0 cannot be dereferenced on node 1. Message-Driven C solves this with a length-delimited pair: pass \`(length, pointer)\` to a remote function and the compiler packs the array elements straight into the message.

## What to watch
- In \`remote_bulk.c\`, \`sum_array(sizeof(values), values)@1\` copies all eight integers (\`0..7\`) into one bounds-checked packet.
- Node 1 sums them (\`28\`), adds \`computer()\` (\`1\`), and returns \`INT(29)\`.
- PACKETS shows the multi-word payload length right in the packet list.

## Try it
Click Run remote_bulk.c to send an eight-word array across the mesh.
`,
    action: { label: 'Run remote_bulk.c', run: ide => runFile(ide, '/examples/remote_bulk.c', 2) },
    done: ide => resultIs(ide, '/examples/remote_bulk.c', 29n),
    layout: () => stage(editing(), split('y', .5, leaf('machine'), leaf('packets'))),
  },
  {
    id: 'local-state',
    part: 'Part 2: Message-Driven C',
    title: 'Private memory on each node',
    text: `
Every processor in the J-Machine holds its own copy of globals and \`_Thread_local\` variables. Running the same function on two different nodes updates two completely separate copies of state — no locks needed for local data.

## What to watch
- In \`thread_local.c\`, both nodes start with \`counter = 3\`, \`internal_total = 4\`, and \`calls = 1\`.
- \`update(2)\` runs locally on node 0 and returns \`13\`.
- \`update(5)@1\` runs on node 1's own untouched state and returns \`17\`, for a combined total of \`INT(30)\`.

## Try it
Click Run thread_local.c. You can also inspect node 0 and node 1 separately in MACHINE.
`,
    action: { label: 'Run thread_local.c', run: ide => runFile(ide, '/examples/thread_local.c', 2) },
    done: ide => resultIs(ide, '/examples/thread_local.c', 30n),
    layout: () => stage(editing(), leaf('machine')),
  },

  // ── Part 3: Inspecting the network ─────────────────────────────────────────
  {
    id: 'packets',
    part: 'Part 3: Network and debugging',
    title: 'Trace a message across the mesh',
    text: `
Every message that crosses the J-Machine network is recorded in PACKETS: which C line sent it, when it entered and left the routers, which handler ran at the destination, and which reply resolved a future.

## What to watch
- Selecting a packet highlights its actual route in amber and its expected X-Y-Z route as a dashed line in ROUTING GEOMETRY.
- Use filters like \`dst=1\` in PACKETS to narrow busy traces, or click Send source and Handler to jump straight to the code.
- Open [Causal history](doc:history) to scrub backward cycle by cycle or save a trace archive.

## Try it
Click Select the first packet to inspect the first message of \`remote_call.c\`. Read more in [Packet inspection](doc:packets).
`,
    action: { label: 'Select the first packet', run: ide => selectFirstPacket(ide) },
    done: ide => ide.compiledPath === '/examples/remote_call.c' && ide.network?.selectedPacket != null,
    layout: () => split('x', .5, split('y', .6, leaf('packets'), leaf('listener')), split('y', .45, leaf('tutorial'), leaf('geometry'))),
  },
  {
    id: 'contention',
    part: 'Part 3: Network and debugging',
    title: 'Watch congestion on 16 nodes',
    text: `
When several nodes send to the same destination at once, input queues fill up and push backpressure upstream through the routers. \`message_hotspot.c\` makes this visible on a \`4 × 4\` mesh by having four senders converge on node 5.

## What to watch
- In ROUTING GEOMETRY, links grow thicker as traffic rises, and red marks a blocked router input.
- Click any node to see its queue occupancy and stall causes in WAITING.
- Press \`F5\` while running to pause mid-flight, or set [Network breakpoints](doc:breakpoints) in PACKETS to stop automatically on stalls or delivery.

## Try it
Click Run message_hotspot.c to compile and run the 16-node hotspot test.
`,
    action: { label: 'Run message_hotspot.c', run: ide => runFile(ide, '/examples/message_hotspot.c', 16) },
    done: ide => finished(ide, '/examples/message_hotspot.c'),
    layout: () => split('x', .55, split('y', .6, leaf('geometry'), leaf('waiting')), split('y', .45, leaf('tutorial'), leaf('machine'))),
  },

  // ── Part 4: Parallel computing & graphics ──────────────────────────────────
  {
    id: 'graphics',
    part: 'Part 4: Parallel computing',
    title: 'Draw directly from node memory',
    text: `
Any program that defines \`display_width\`, \`display_height\`, and a \`display_pixels\` array turns its memory into a live picture. When multiple nodes define those arrays, GRAPHICAL DISPLAY tiles them into a single mosaic.

## What to watch
- \`distributed_mandelbrot.c\` runs on four nodes; each node renders its own \`16 × 16\` quadrant in parallel.
- The picture fills in live as each node writes pixels into memory.
- Click any pixel in GRAPHICAL DISPLAY to see its owning node, word address, and RGB value, or export a PNG — see [Graphical display](doc:display).

## Try it
Click Build and run the Mandelbrot image to build from \`build-graphics.jm\` and watch all four tiles draw.
`,
    action: {
      label: 'Build and run the Mandelbrot image',
      run: async ide => {
        if (ide.debug?.running) { ide.pause(); await settled(ide); }
        ide.selectBuildFile('/home/user/build-graphics.jm');
        ide.selectBuildTarget('/build/mandelbrot.image');
        await ide.build('/build/mandelbrot.image');
        await ide.loadArtifact('/build/mandelbrot.image', { project: '/home/user/build-graphics.jm' });
        ide.perform(() => ide.execute());
      },
    },
    done: ide => ide.imagePath === '/build/mandelbrot.image',
    layout: () => split('x', .55, split('y', .65, leaf('display'), leaf('listener')), split('y', .45, leaf('tutorial'), leaf('machine'))),
  },
  {
    id: 'life',
    part: 'Part 4: Parallel computing',
    title: 'Game of Life on 16 nodes',
    text: `
\`life16.c\` splits a \`16 × 16\` wrap-around Game of Life board into sixteen \`4 × 4\` tiles — one per processor on the \`4 × 4\` mesh.

To update a tile's edge cells, each node needs its neighbors' border cells (its "halo"). Each generation, node 15 gathers every tile's four edges packed into a single word, assembles each tile's border neighbors, and sends them out. Receiving that message triggers the tile to compute and draw its next generation without ever flooding the network.

## What to watch
- GRAPHICAL DISPLAY stitches all sixteen tiles into one live board.
- ROUTING GEOMETRY shows traffic radiating to and from coordinator node 15.
- Because every hardware cycle is simulated accurately, each generation takes a few seconds. This step marks itself done once the board visibly evolves and keeps running until you advance.

## Try it
Click Run life16.c on 16 nodes to watch distributed Conway's Life come alive.
`,
    action: { label: 'Run life16.c on 16 nodes', run: ide => runFile(ide, '/examples/life16.c', 16) },
    done: ide => evolved(ide, '/examples/life16.c', 900000n),
    layout: () => split('x', .55, split('y', .65, leaf('display'), leaf('listener')), split('y', .45, leaf('tutorial'), leaf('geometry'))),
  },
  {
    id: 'heat',
    part: 'Part 4: Parallel computing',
    title: 'Simulate heat flow on the mesh',
    text: `
\`heat16.c\` solves a classic parallel benchmark from the original 1990s J-Machine: steady-state heat flow across a \`16 × 16\` plate. Two spots are held hot and two cold; on every sweep, each remaining cell becomes the average of its four neighbors until temperatures settle.

## What to watch
- Just like Life, the sixteen tiles exchange packed border temperatures through node 15 on every sweep.
- GRAPHICAL DISPLAY maps temperature from black through red to bright amber as heat spreads from the sources.
- Press \`F5\` at any point to pause a sweep and inspect its messages in PACKETS or WAITING.

## Try it
Click Run heat16.c on 16 nodes and watch the temperature gradient smooth out across the plate.
`,
    action: { label: 'Run heat16.c on 16 nodes', run: ide => runFile(ide, '/examples/heat16.c', 16) },
    done: ide => evolved(ide, '/examples/heat16.c', 900000n),
    layout: () => split('x', .55, split('y', .65, leaf('display'), leaf('listener')), split('y', .45, leaf('tutorial'), leaf('geometry'))),
  },
  {
    id: 'mesh',
    part: 'Part 4: Parallel computing',
    title: 'Scale up to 512 nodes',
    text: `
The largest configuration in this workbench is a full \`8 × 8 × 8\` 3-D cube of 512 independent processors and routers.

In \`mesh512.c\`, node 0 at corner \`(0, 0, 0)\` sends an array across all three dimensions to node 511 at the opposite corner \`(7, 7, 7)\`. Node 511 fetches the linked code on demand over the network, sums the array, adds its rank (\`511\`), and returns \`INT(539)\`.

## Good to know
- The 512-node simulator is a ~40 MB WebAssembly module and runs slower than the small meshes — watch the status bar at the bottom for download and progress updates.
- ROUTING GEOMETRY switches to a 3-D overview when narrow; use Go to node to jump to any rank or \`x,y,z\` coordinate.

## Try it
Click Run mesh512.c on 512 nodes to watch a message traverse all 512 processors.
`,
    action: { label: 'Run mesh512.c on 512 nodes', run: ide => runFile(ide, '/examples/mesh512.c', 512) },
    done: ide => resultIs(ide, '/examples/mesh512.c', 539n),
    layout: () => split('x', .55, split('y', .6, leaf('geometry'), leaf('listener')), split('y', .45, leaf('tutorial'), leaf('machine'))),
  },

  // ── Part 5: Making the workbench yours ─────────────────────────────────────
  {
    id: 'project',
    part: 'Part 5: Workspace and tools',
    title: 'Organize builds with build.jm',
    text: `
When you work on several programs or node counts, a \`build.jm\` file records each target's inputs, node count, and output path using short Ninja-style rules (\`jmc\`, \`copy\`, \`phony\`).

## What to watch
- BUILD shows every target's inputs, status, and why it needs rebuilding.
- Unchanged targets are skipped automatically by content hash, even across browser reloads.
- Clicking the button below also clears the breakpoint from step 3 so \`/build/main.image\` runs straight to completion.

## Try it
Click Build, load, and run /build/main.image. Read the full syntax in [Project builds](doc:build).
`,
    action: {
      label: 'Build, load, and run /build/main.image',
      run: async ide => {
        if (ide.debug?.running) { ide.pause(); await settled(ide); }
        ide.openFile('/home/user/main.c', { focus: false });
        for (const bp of ide.breakpoints('/home/user/main.c')) ide.toggleBreakpoint(bp.line);
        ide.selectBuildFile('/home/user/build.jm');
        ide.selectBuildTarget('/build/main.image');
        await ide.build('/build/main.image');
        await ide.loadArtifact('/build/main.image', { project: '/home/user/build.jm' });
        ide.perform(() => ide.execute());
      },
    },
    done: ide => ide.imagePath === '/build/main.image' && !!ide.debug?.completed,
    layout: () => split('x', .55, split('y', .6, leaf('build'), leaf('listener')), split('y', .45, leaf('tutorial'), leaf('machine'))),
  },
  {
    id: 'files',
    part: 'Part 5: Workspace and tools',
    title: 'Save, copy, and export your work',
    text: `
Your files stay right in this browser's storage for this site, organized into three folders:

- \`/home/user\` holds your own editable files and project graphs.
- \`/examples\` holds read-only starter programs you can copy anytime.
- \`/build\` holds compiled machine images.

Save keeps the last five versions of every file, Trash is recoverable, and Export downloads a single file or a full JSON backup of your workspace — see [Files and drafts](doc:files).

## Try it
Click Copy remote_call.c into /home/user to make your own editable copy. You can also use \`ls\`, \`cd\`, \`cp\`, \`mv\`, \`edit\`, and \`trash\` in LISTENER.
`,
    action: {
      label: 'Copy remote_call.c into /home/user',
      run: ide => {
        const target = ide.uniquePath('/home/user/my_remote_call.c');
        ide.fs.copy('/examples/remote_call.c', target);
        ide.openFile(target, { focus: false });
      },
    },
    done: ide => ide.fs.files().some(path => /^\/home\/user\/my_remote_call.*\.c$/.test(path)),
    layout: () => stage(editing(), leaf('files')),
  },
  {
    id: 'desktop',
    part: 'Part 5: Workspace and tools',
    title: 'Navigate like a pro (and dig deeper)',
    text: `
You have seen the full stack — from a single recursive function to a 512-node 3-D mesh. Here is how to make the desktop fast to drive:

- \`M-x\` (\`Alt+X\` or \`Cmd/Ctrl+Shift+P\`) searches every command, window, and file.
- \`F1\` opens the manual for whatever window or button has focus; type \`help\` in LISTENER for CLI commands.
- Drag any title bar onto another window's edge to dock it, double-click a title to zoom, or pick a preset from Layout.

## Learn more about the hardware
The original J-Machine was built at MIT (1988–1993) by William Dally's group. Read [Architecture of a Message-Driven Processor](https://people.eecs.berkeley.edu/~kubitron/courses/cs258-S02/handouts/papers/dally-architecture.pdf), [MIT AI Memo 1069](https://www.bitsavers.org/pdf/mit/ai/aim/AIM-1069.pdf), [The J-Machine Network](https://doi.org/10.1109/ICCD.1992.276305), [An Architectural Evaluation](https://people.eecs.berkeley.edu/~kubitron/courses/cs258-S08/handouts/papers/p224-noakes.pdf), Daniel Maskit's [Message-Driven C thesis](https://doi.org/10.7907/Z9J38QKJ), or the open-source SystemVerilog + Lean 4 repository at [github.com/ranvier-labs/j-machine](https://github.com/ranvier-labs/j-machine).

## Try it
Click Show the development layout to start coding, or browse [Example programs](doc:examples). Reopen this tour anytime from Tutorial in the header.
`,
    action: { label: 'Show the development layout', run: ide => ide.services.layout('development') },
    layout: () => stage(editing(), leaf('machine')),
  },
];
