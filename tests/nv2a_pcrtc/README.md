# PCRTC interrupt acknowledgement regression

Windows x64 synthetic test; no game data is used.

Configure this directory with CMake, build, and run `nv2a_pcrtc_test`.
The fixture checks MOV-store decoding (including SIB displacement, REX,
high-byte registers, immediate sign extension and unsupported/truncated
instructions), real read-only-page write faults, W1C acknowledgement,
interrupt enable/masking, preservation of unrelated interrupt bits,
poll-before-handler ordering, ordinary registers, and destroy/recreate.

The runtime uses two views of one mapping. Guest reads remain direct;
PCRTC-page MOV writes fault and update the device alias synchronously.
Unlike making the guest page temporarily writable, this leaves no interval
where a second guest writer can bypass register semantics. Unknown store
instructions are rejected, not skipped. Only PCRTC interrupt pending/enable
semantics are modeled here; this is not a complete NV2A MMIO implementation.

The source of truth for W1C and pending/enable behavior is xemu's
`hw/xbox/nv2a/pcrtc.c` and IRQ update logic. Other hosts keep the existing
legacy aperture fallback; they do not receive this Windows VEH fix.
