# Historical compiler and program evidence

No one has located the original J-Machine software distribution. This document records the primary historical artifacts we found and distinguishes clean-room adaptations from original published code.

## Message-Driven C

Daniel Maskit's Caltech master's thesis, *A Message-Driven Programming System for Fine-Grain Multicomputers* (1994), documents a GNU C retarget alongside a linker, archiver, loader, and an approximately 200-word microkernel.

### Primary source record

| Field | Value |
| --- | --- |
| Current archive DOI | `10.7907/Z9J38QKJ` |
| Legacy CaltechTHESIS DOI | `10.7907/z35v-1x17` |
| CaltechAUTHORS record | <https://authors.library.caltech.edu/records/c9tkh-yvy68> |
| Archived PDF | <https://authors.library.caltech.edu/records/c9tkh-yvy68/files/postscript.pdf> |
| Legacy CaltechTHESIS PDF | <https://thesis.caltech.edu/6912/01/Maskit_d_1994.pdf> |
| SHA-256 checksum | `216537b63e215fe06491dec72720898646ae263c8c8ee81b03b8e46ce8b8f3a4` |

The SHA-256 checksum matches both the repository PDF independently retrieved from the current archive on 2026-08-17 and the older repository copy retrieved on 2026-08-16.

### Original examples in the thesis

- **Figure 2.1**: Recursive factorial in Message-Driven C, mapping the recursive call to the next computer with the `@next` extension.
- **Figure 3.3**: A `Hop` program that traverses every computer repeatedly.
- **Figures 4.1–4.3**: C producer code and 108 instructions of generated MDP assembly, showing heap frames, tagged message headers, and direct sends.
- **Figures 5.1–5.2**: One-way and two-way producer-consumer benchmarks.
- **Figures 5.3–5.5**: A parallel Dirichlet/Laplace application and its message handlers.

This list intentionally omits Figure 6.1. That figure sketches a proposed higher-level stream language with `in stream`, `out stream`, parallel blocks, and list-pattern notation. Section 6.4 presents it as language-design work layered above the systems-programming layer—not as a compilable program for the GNU C retarget in Chapters 3–5—so it serves as evidence for a possible future frontend rather than a missing Message-Driven C regression.

### ABI, wire layout, and futures

- **Word-scalar ABI (Section 6.3.1)**: The MDP addresses memory in 32-bit words. Maskit's compiler stores each character in one full word and uses a separate packed string library for four 8-bit codes per word. Our clean-room compiler follows this target-consistent word-scalar ABI: `char`, `short`, `int`, and `long` each occupy one 32-bit payload word while preserving their distinct C ranks and signedness, without simulating byte-addressable storage that the hardware does not provide.
- **Message envelope (Figures 4.2–4.3)**: Our clean-room MDC runtime uses the thesis wire layout: a tagged message header, function identifier, receiver temporary, return length/computer/address, logical argument count, and a length word plus payload for each logical argument. One eight-word array argument therefore produces a 16-word message including the header. The implementation uses the same envelope for both length-one scalars and length-delimited `(int length, int *data)` bulk arguments; its source and generated images remain clean-room work.
- **Futures (Figures 4.5–4.6)**: A `FUT` fault links a saved process header into the unresolved word and executes `SUSPEND`. The `SET` handler writes the result and sends wake messages that restore FIP and the saved register state.

### Clean-room adaptations in this repository

The programs under `compiler/examples/` are attributed adaptations or realizations, not recovered original source files. Reduced iteration counts bound regression time without changing message envelopes, future forcing, handler priority, routing, or reclamation. Comments in each file record the original constants and every adaptation.

- **`compiler/examples/factorial.c`**: Single-node adaptation that removes the remote mapping annotation. Do not treat it as a historical source file.
- **`compiler/examples/historical_factorial.c`**: Attributed adaptation of Figure 2.1's function body and `factorial(n-1)@next` placement. Test scaffolding adds `next = (computer()+1)%computers()` and a `main` function evaluating `factorial(6)`; neither appears in the printed figure.
- **`compiler/examples/historical_hop.c`**: Preserves Figure 3.3's four-tour control flow and remote `Hop(sizeof(int),rep)@next` communication. Because the bare-metal targets lack host `printf`, it records printed values in node-local `hop_visits` and `hop_last` globals and signals completion in `hop_done`.
- **`compiler/examples/historical_producer_one_way.c`**: Attributed executable adaptation of Figure 5.1's producer, eight-word bulk argument, void remote consumer, and receive counter. The printed benchmark sends 1,000,000 messages to computer 8; the bounded regression sends 40 to logical rank 1. It replaces `exit` with an observable completion word, adds a payload checksum to prove all eight words were read, and relies on the MDC runtime's automatic bulk-block reclamation instead of the original explicit `msgFree` call.
- **`compiler/examples/historical_producer_two_way.c`**: Preserves Figure 5.2's two loops—the first issues remote calls into an array of deferred return values, and the second reads that array to force completion. The printed benchmark runs 2,500 sets of 40 calls to computer 8; the regression runs two sets of eight calls to rank 1. The consumer still returns its local zero-valued `j`, while added receive-count and payload-checksum globals provide observable bare-metal instrumentation. Both simulators require all 16 arrivals, a zero return sum, 14 process-level `FUT` faults, and reclaimed process and bulk blocks.
- **`compiler/examples/historical_dirichlet.c`**: Attributed executable realization of Figures 5.3–5.5, which publish parallel Dirichlet decomposition and message-handler pseudocode rather than compilable source. It preserves distributed node initialization, the initial global-norm barrier, neighbor-face sends, receive counting, a norm barrier after each timestep, and the terminate-or-restart control path. A four-node ring replaces the unavailable file-loaded graph, and deterministic integer smoothing replaces the unavailable numerical library. The regression terminates only after all four nodes converge to value 5 at step 5 and the coordinator receives final value/step checksums of 20. Run `bazel test //compiler:historical_dirichlet_rtl_test` to check those exact words independently in the golden C++ model and a four-node Verilator mesh.

## Other original environments

- **J-Machine project page**: The archived page identifies Concurrent Smalltalk and Message-Driven C as the two supported programming environments:
  <https://web.mit.edu/sctv/old_sites/20011127005141/http%3A/cva.stanford.edu/j-machine/cva_j_machine.html>
- **MIT thesis**: Richard Lethin's 1997 MIT thesis, *Message-Driven Dynamics*, credits Waldemar Horwat with the CST compiler, COSMOS, and an MDP simulator, and credits the Caltech group with the GNU C port:
  <https://www.bitsavers.org/pdf/mit/lcs/tr/MIT-LCS-TR-0721.pdf>

## Recovery status

Searches covered the original MIT/Stanford project pages, CaltechTHESIS, MIT DSpace/Bitsavers, the Internet Archive index, and public source-code search. Papers, listings, and example descriptions survive, but no buildable MDC, CST, or COSMOS source archive turned up.

If you recover original source material later, store it verbatim under a new `upstream/` directory with its URL, retrieval date, checksum, and license.
