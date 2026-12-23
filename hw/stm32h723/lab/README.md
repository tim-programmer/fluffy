# Cortex-M7 pipeline lab

`lab.py` runs hundreds of generated instruction sequences per image on the
STM32H723, from ITCM with DTCM data and both caches off, and returns the
cycles of each. It writes RAM only and returns to the DFU bootloader, also
after a fault or a hang. A sequence can set `ACTLR`, whose bits turn off
the branch cache, dual issue and early `ADD` and `SUB` results one at a
time. `gen.py` makes random sequences, `model.py` predicts them:

```sh
python3 hw/stm32h723/lab/model.py 1000   # Two sets of programs from this seed
```

The model that Fluffy uses is `src/core/m7_pipeline.hpp`, which started as
`model.py`. `pipeline_fit.hpp.txt` is the version whose constants the
`fit.py`, `rf.py` and `srch.py` searches could set. What the chip showed:


- Two instructions issue per cycle, in order. Bit-field, extend, `REV`,
  `CLZ`, `SEL` and parallel instructions issue only first. One shifted
  operand, one multiply and one store per pair, and no multiply with a
  store. `LDRD` and `STRD` issue alone. Two loads pair if they are to
  different words of a doubleword.
- Data processing gives its result after two cycles, or one for `ADD` and
  `SUB` that issue first and for shifts, if their operands are ready.
  Multiplies and halfword loads take three. Addresses and shifted operands
  are read a cycle before others, accumulators a cycle later and store data
  two.
- Instructions are fetched eight bytes a cycle, aligned. This is what makes
  a loop's cycles depend on its address.
- A branch predicted taken costs nothing and can pair with its target. The
  predictor is a two-bit counter for each branch, without history. A second
  miss in a row goes to the strong state of the other direction. A new
  entry starts as weakly taken. A miss costs three to six cycles, fewer the
  earlier the flags were set.
- A load that overlaps a store still in the store buffer waits for it, about
  five cycles. Loads go before buffered stores, so a stream of both to one
  bank stalls from the sixth pair. Byte and halfword stores take longer.

- The branch cache has four sets of 16 ways and replaces the oldest entry,
  however often used. `BPIALL` does not empty it.
- `MRS`, `MSR`, `CPS`, `DSB` and `DMB` wait for the instruction before and
  take four cycles by themselves, from either memory (`mrsx.py`,
  `mrsy.py`).

With `LABAXI=1` the sequences run from AXI SRAM instead (`lab_axi.ld`).
The scripts that import `ax.py` do so unless `LABITCM=1` is set.

- Code comes in lines of 32 bytes, a doubleword a cycle, and the next
  line's first follows five cycles after. Neither a taken branch nor a
  wrong prediction stops a line that is being read (`ax3.py`, `ax4.py`).
  Streams of 16-bit instructions get a line in 8 and 9 cycles by turns
  (`nw.py`).
- A load takes five cycles more than from DTCM, and nothing issues
  meanwhile. Loads of two words of one doubleword that issue together are
  one read. A load and a line of code wait for each other (`axd.py`,
  `score.py`).
- The store buffer keeps the last stores for as long as nothing pushes them
  out, and a load of the same bytes is then as fast as from DTCM. Stores to
  the same 32 bytes are written together (`axf.py`, `axs.py`).

`score.py board` measures the AXI tables, and `score.py fluffy` compares
Fluffy with them. Set `FLUFFY` to use another build than `build/gcc`.

Do not leave `FAULTMASK` set in a sequence. The USB boot ROM then runs with
its interrupts off, and the board needs a reset.
