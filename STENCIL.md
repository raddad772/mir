# AArch64 stencil checkpoint

`MIR_STENCIL_CONST dst, parameter_id, initial_bits` defines one I64 value.
`parameter_id` and `initial_bits` must be unsigned immediate operands. The
compiler treats the value as unknown: it can optimize uses of the result, but
must not fold `initial_bits` into surrounding operations. The interpreter uses
`initial_bits` for the unpatched reference instance. A patched instance is a
different program instance and must be compared with a reference evaluation
using the patched parameter values. Every occurrence of the same parameter ID
must use the same initial bits and must receive the same patched bits.

Set `MIR_func.machine_code_stencil` before `MIR_gen` to request a stencil. The
callback receives offsets relative to `MIR_func.machine_code`, after AArch64
layout settles. The patch array belongs to MIR and must be copied by the
callback. `code_len` includes the final 16-byte alignment padding;
`executable_len` ends immediately after the terminal JRET. A packed
fall-through copy uses `executable_len`, never the padding. The caller must
copy and patch privately, then publish the complete executable sequence.

`MIR_STENCIL_PATCH_CONST64` identifies 16 bytes: MOVZ with shift 0, then MOVK
with shifts 16, 32, and 48, all writing `reg`. To instantiate arbitrary 64-bit
bits, replace only each instruction's imm16 field (bits 5 through 20). Check
the original opcode, shift, and destination register first. A separate record
is emitted for each occurrence of a parameter ID. `MIR_STENCIL_PATCH_JRET`
identifies the final four-byte `BR Xreg`. A direct `B` replacement requires a
word-aligned signed 26-bit instruction displacement; a NOP permits fall-through
only when the next body starts immediately after this slot. `LOCAL_ABS64` is
reserved for future local absolute address relocations and is not produced by
the first subset.

The accepted subset is a preserve-none JRET function with a single terminal
branch, no stack frame, no spill, no call, no memory operand, no internal
branch or address relocation, and only the backend's listed scalar integer
operations. Unsupported shapes fail stencil generation explicitly. Ordinary
functions are unaffected. Other targets reject stencil generation.
