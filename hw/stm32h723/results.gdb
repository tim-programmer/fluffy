# SPDX-License-Identifier: Apache-2.0
# Common to OpenOCD and Fluffy. Read the result before the semihosting call.
hbreak *probe_done
continue
if $pc != (unsigned int)&probe_done
  echo Unexpected stop before probe_done\n
  quit 1
end
printf "CPUID=%08x SMUAD=%u UDIV=%u SVC_IPSR=%u restored_r2=%u\n", $r4, $r5, $r6, $r7, $r2
printf "DWT empty=%u adds16=%u svc=%u\n", $r8, $r9, $r10
if $r11 != 0x20026
  echo Probe failed\n
  quit 1
end
delete breakpoints
disconnect
