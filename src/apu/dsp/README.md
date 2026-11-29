# Diagnostic DSP execution candidate

Separate offline `gp-59d2-experiment-v1` additionally assumes exact GP 59D2
equals 5BD2. Requires both captured scratch extents; circular copies/writeback
are real, hardware interpretation hypothetical. Prior modes remain unchanged.
Original replay reaches unsupported 49E2; no real DSP playback/CPU ACK proven.
See project DSP_EXECUTION_PLAN.md increment 31. EP/CA and other controls remain
unsupported; no automatic fallback or live integration.

`McpxDspDmaProbe.experimental_bit9` is an explicitly user-authorized offline
approximation for GP-only exact 59E0/59E2, assuming no extra bit-9 behavior.
Requires actual backing/copy before EOL. Selected only by the offline
`bit9-backed-experiment-v1` CLI mode; not strict defaults or live playback.
Immediate service currently misses the original GP RUNNING observation;
see project DSP_EXECUTION_PLAN.md increment 29. EP, 59D2 and CA remain unsupported. Synthetic
transport tests are not original firmware execution or hardware validation.

`McpxDspDmaProbe.effects_msb` explicitly selects RE-described format-2
4BD0/4BD2 circular transport. It is off by default; existing strict callers
remain unchanged. Synthetic tests cover conversion, wrapping, offset writeback
and copy-before-EOL. No live integration or hardware accuracy claim; unknown
59xx controls remain rejected. No original-bootstrap CLI mode enables it.

Offline `single-frame-experiment-v1` explicitly supplies one frame stimulus
at the first halt (C5 bit 1 plus halt release), without ticks, DMA service or
automatic cadence. Subsequent halts park; faults remain faults. Exit 2=fault,
3=budget exhausted, 4=parked, none means successful command completion.
This user-authorized diagnostic stimulus is not a hardware scheduler or live
playback mode. Unknown CA and DMA controls remain unsupported.

Offline `dsp_program_probe <private-capture> gp|ep counter-halt-experiment-v1`
adds an explicitly experimental C4=1 instruction-boundary park to the counter
profile. Exit 4 means halted with no wake source, not command completion.
No frame/IRQ/status/DMA event is generated; other C4 accesses are unsupported.
Strict and counter-only modes, the interpreter core, and live playback are
unchanged. Counter/halt tests are synthetic, not hardware validation.

Linked into the APU/game, but not driving guest DSP state or audio output.
`RECOMP_APU_DSP_BOOT_PROBE=1` executes a bounded private copy of each loaded
bootstrap with no accepting peripheral handlers. Default playback is unchanged.

`interp/dsp_cpu.c`, `dsp_cpu.h`, `dsp_cpu_regs.h`, `dsp_emu.c.inc` and
`dsp_dis.c.inc` derive from xemu commit
`f9b14039e5bb56ae2d8f028e31e7cc19f13f7e12`, directory
`hw/xbox/mcpx/apu/dsp/interp`. Original copyright notices are retained.
These files and the local adapter are GPL-2.0-or-later, NOT MIT; see
`interp/COPYING`. Review distribution/linking obligations before integration.

Local changes replace QEMU glue, add guarded program-fetch/write hooks,
and stop explicitly on unsupported instructions, peripherals and bounds.
STOP/WAIT/RESET are not implemented as successful no-ops. Assertions remain
active in Release. Unsigned address subtraction is written explicitly.

The harness serializes calls because upstream decoder caches are shared.
Its unloaded-program guard is diagnostic policy, not a hardware claim.
Reset, instruction coverage, cycle counts, AGU behavior and exception behavior
still require hardware-manual and original-program validation.

Standalone tests build through `tests/dsp_interpreter`. Synthetic tests contain no game assets.
`dsp_program_probe` takes a private 8192-byte padded-24-bit bootstrap image and
`gp` or `ep`, with a 100000-instruction budget. Exit 2 means a reported fault;
exit 3 means budget exhaustion, not completion. Never publish captured firmware.
An optional `disassemble [start]` argument decodes up to 128 words from the
specified word address (default zero), without executing them.
Alternatively `dma-probe` enables only the offline candidate DMA-register
controller. It has no scratch resolver or frame/counter injection; unsupported
operations still fault. This option never changes the live playback device.
Explicit `counter-experiment-v1` selects an offline hypothetical counter plus
the same diagnostic DMA registers. It accepts only its documented B-block
profile, advances after completed modeled cycles and never supplies frame
events, backing or DMA service. C4 remains unsupported. See the root project's
`docs/DSP_COUNTER_EXPERIMENT.md` for assumptions, limits and reproducibility.
`dsp_counter_experiment_test` tests this model, not hardware accuracy. Mode
selection has no environment-variable or live-game fallback.
Linear output includes data and may contain incomplete inherited decoder
text; verify against instruction words and hardware documentation.

MOVEC faults explicitly for zero-width/missing control-register entries rather
than silently discarding VBA values. EP/SZ have 24-bit storage and retain prior
values across diagnostic hardware resets; fresh allocation zeroing is host
policy, not hardware power-on state. SC storage and push/pop tracking are
implemented, and SSH/SSL preserve 24-bit halves. Real 56300 register, stack and AGU
semantics remain incomplete; the inherited internal LCSAVE slot overlaps VBA.
Unsupported OMR mode bits fault before register/flag changes. SEN supports only
coherent resident SP=SC stacks through 14 frames; required spill/fill, exceptions,
inconsistent/nonresident states and unsupported stack forms fault explicitly.
Single/double-frame operations preflight unsupported boundaries before operand
or stack side effects. This is not a complete stack-extension implementation.
GP mixbuffer aliases are unavailable on EP; EP X/Y bounds are enforced.
Zero-count REP now skips its one-word body,
as recorded in MCPX GP hardware corpus banks b2/b4 of the pinned research toolkit.
Neither change establishes complete GP/EP execution or replaces passthrough.

`dsp_stack_plan.h` is an isolated, test-only extended-stack transition candidate.
Its synthetic LIFO tests do not verify external word order, exception/timing
semantics or real MCPX spill/fill. It is not called by the instruction core;
resident SEN handling does not use this planner. See the project's DSP execution
plan for the latest verified test revision. The formerly pending test-only edit
now passes both builds.
