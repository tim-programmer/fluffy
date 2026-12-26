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
- An entry is there 7 cycles after its branch. A branch that runs again before that gets a second
  entry (`b3.py`). Which of the two is found shows in short loops from the first time they run
  (`b1.py`, `b4.py`), and goes by their places in the set (`b2.py`). `holdb.py` has random ones to
  judge a rule by.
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

`mt.py` makes sequences that load and store several registers and `ex.py` makes exceptions, with
the stack or the data in AXI SRAM. `fastrun.py` runs both, many images at once in Fluffy. The sets are
`m1.py` to `m8.py` (transfers alone, in sequences, as patterns of stores, and of floating-point registers),
`h1.py`, `h2.py` and `h2x.py` (handlers and their returns), `h3.py` to `h7.py` (exceptions while a
write comes due, or that make a line go), `c1.py` to `c3.py` (loads that meet lines of code, with
`LABAXI=1`), `c4.py` (which stores follow a line that was made to go), `c5.py` and `c6.py`
(the samples of `batch.S` as they stand there), `c7.py` (what such a line costs the code after it), `e1.py` (the SVCs
of `split.inc` with the stack at the end of DTCM, with `LABAXI=1`), `e2.py` (stores to DTCM whose base
register is there), and `hold.py`, `holdx.py` and `holde.py`
(random sequences, without and with an exception, and with bases at the end of DTCM, to judge a rule by;
change the seed once it has been used to find one):

```sh
python3 hw/stm32h723/lab/m1.py dry     # Fluffy only: do this first, as a bad sequence can hang the board
python3 hw/stm32h723/lab/m1.py board   # measure, and save the results in build/lab
python3 hw/stm32h723/lab/m1.py         # compare Fluffy with what was saved
```

`ex.case()` leaves the cycle counter in r12 after each pass, and r1 has the start time. A sequence that
needs an address of its own can keep it in r7 or r11. The lab's own stack ends where DTCM does, and its
results are collected at 0x20010000: a sequence that stores there has to put back what it finds. With
`LABAXI=1` the vectors go to 0x24014000, so an image must end before that.

Do not stop a script while the board runs. A transfer that was cut off leaves the board in the middle of a
download, and `dfu` reports "DFU device is not idle" until it gets a `DFU_ABORT` request or a reset.

- `LDM` and `POP` take 5 or 6 cycles for each line of 32 bytes they go on in. `STM` and `PUSH`
  store a doubleword a cycle.
- A load of up to four doublewords that are still in the store buffer comes from there. When a
  line has to go to make room, what was stored first is the first to be gone (`m8.py`).
- An exception frame goes to the store buffer like a `PUSH` of eight registers. A return is quick
  while its last doubleword, with PC and xPSR, is still there (`h2.py`, `h2x.py`).

- A load goes before the next line of code or after it by when it would issue: it waits for a line
  whose last bytes are less than 3 cycles away, and up to 4 cycles after them it is read first,
  which makes the next line 5 cycles later (`c1.py`, `c2.py`).
- The vector and the handler's first line wait for a write that has started, and the first line read
  after a store takes a cycle more (`h3.py`, `h4.py`, `h5.py`).
- A line that a store makes go is written a cycle later for each doubleword it has, and at least 4
  cycles after the last store to it (`c6.py`, `c7.py`).
- A store to a line that was made to go follows it until just after it is written (`c4.py`). An
  exception frame in DTCM makes a line go when four doublewords wait (`h6.py`, `h7.py`), or three if SP
  was at the end of DTCM (`e1.py`), as does a store of two words with its base there (`e2.py`).

`k1.py` is the first for the caches. It reads their registers and times loads and stores in AXI SRAM with the
data cache off and on: hits, misses, which lines stay in a set, and lines pushed out. `k1.py board` runs it
three times and says what differs. `k2.py` measures the data cache in time (what is left of a missed line, streams of misses
and stores, `memset`, lines pushed out, the MPU's attributes), and `k3.py` the instruction cache. `k4.py` has loads after stores that hit, `k5.py` how fast such stores leave the store buffer,
and `k6.py` transfers of several registers. `kc.py` is what they share. `k7.py` makes random sequences to judge a rule by: set `SEED` to one
that has not been used, and `COUNT` for more or fewer. `k8.py` has exceptions with their parts in either memory and each cache on or off, `k9.py` those that miss, chains
and floating-point frames, and `k10.py` random ones, with `SEED` and `COUNT` (660001 to 660003 are used). `k11.py` has handlers with `MRS`, and `k12.py` barriers after a return. `RUNS` sets how often the board runs them. Importing `kc.py` clears `LABAXI`, so set it after that.

`f1.py` to `f4.py` are for flash. They write to the last sector, at 0x080E0000, and nothing else: keep a copy of the flash first, and leave the other sectors and the option bytes alone.
`f1.py` has blocks of code and loads, `f2.py` random sequences to judge a rule by (`SEED`, 770001 and 770002 are used), `f3.py` pairs of loads from flash and AXI SRAM, from ITCM and without an image, and
`f4.py` exceptions (`SHIFT`, `ACRS`, `KINDS`). Each prints how it is used. For `f1.py`, `f2.py` and `f4.py` make an image and write it before `board`:

```sh
SEED=770003 python3 hw/stm32h723/lab/f2.py image
SEED=770003 python3 hw/stm32h723/lab/f2.py dry
dfu-util -d 0483:df11 -a 0 -s 0x080e0000 -D build/lab/flash7_770003.bin
SEED=770003 python3 hw/stm32h723/lab/f2.py board
```

`r1.py` compares other clocks. With `CLOCK` set to 1, 2 or 3 `lab.S` runs any script's probes with the core at 64 MHz and AXI at 32, both at 84, or 168 and 84, and puts the clocks back
before the boot ROM runs again. It leaves the core voltage alone, which allows no more than 170 and 85 MHz. Results go to `build/lab/clock1` and so on. Fluffy runs
the images of `CLOCK=1` with `bus-divider = 2`, but not the others, which wait for a PLL. `k13.py` compares parts of AXI SRAM. `r1.py flash` needs the image of `f1.py` in flash:

```sh
python3 hw/stm32h723/lab/r1.py board
python3 hw/stm32h723/lab/r1.py flash
python3 hw/stm32h723/lab/r1.py
```

`score.py board` measures the AXI tables, and `score.py fluffy` compares
Fluffy with them. Set `FLUFFY` to use another build than `build/gcc`.

Do not leave `FAULTMASK` set in a sequence. The USB boot ROM then runs with
its interrupts off, and the board needs a reset.
