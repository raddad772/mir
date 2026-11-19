# AArch64 faultable store edge

`MIR_FAULT_STORE(label, mem_dst, value)` is an experimental scalar store with
two control-flow successors. Normal execution stores `value` to `mem_dst` and
falls through. A signal handler may instead commit the faulting store exactly
once, then resume at the exported exceptional successor. The source must be a
register. Supported memory types are signed or unsigned 8-, 16-, 32-, and
64-bit integers, binary32, and binary64. The exceptional label is local to the
function. Ordinary MIR stores and other target backends are unchanged.

Set `MIR_func.machine_code_fault_store` before eager `MIR_gen`. For every
surviving fault-store occurrence, including compiler-created copies, the
callback receives the final byte offset of the actual AArch64 store word, the
final byte offset of its exceptional landing, and the post-allocation MIR
instruction. Offsets are relative to the published function body. The
instruction pointer is valid only during the callback. Its memory operand
retains `code_marker`, if supplied by the frontend; an independent
`machine_code_marker` callback also reports that marker at the same store PC.

MIR constructs a private, out-of-line landing block for each fault store before
CFG construction. The optimizer and allocator see the exceptional edge.
Edge-specific PHI copies and reloads execute after the landing label, never on
the normal hot path. The exported target is the final landing label after
allocator edge rewrites, so a handler must use the callback offset rather than
the frontend label. A final verifier rejects a lost or shared landing edge.

The handler must validate the reported store, commit its memory effect using
the allocated operands, and resume at the exceptional offset. The handler must
also preserve the host register and stack state at the faulting instruction;
MIR does not snapshot or reconstruct that state. The interpreter takes only
the normal edge and performs the store. The first backend subset requires one
directly encodable scalar store word; unsupported addressing forms fail
generation explicitly. No helper call or normal-path branch is emitted.
