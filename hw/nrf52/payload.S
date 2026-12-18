// SPDX-License-Identifier: Apache-2.0
// The RAM program, as built by build.sh, and where its loader_return word is.
  .section .rodata
  .balign 4
  .global payload, payload_end, loader_return_offset
loader_return_offset: .word LOADER_RETURN_OFFSET
payload:
  .incbin PAYLOAD
payload_end:
