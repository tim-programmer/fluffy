# SPDX-License-Identifier: Apache-2.0
hbreak *batch_done
continue
if $pc != (unsigned int)&batch_done
  quit 1
end
dump binary memory build/dfu/fluffy.bin 0x24009000 0x24009400
disconnect
