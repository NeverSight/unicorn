# x86 execution throughput

Build the optional benchmark on a POSIX host with monotonic and per-thread CPU
clocks. From the Unicorn source directory, run

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release -DUNICORN_ARCH=x86 \
  -DUNICORN_BUILD_TESTS=ON -DBUILD_SHARED_LIBS=OFF
cmake --build build-perf --target bench_x86_throughput --parallel
build-perf/bench_x86_throughput
build-perf/bench_x86_throughput conditional
```

The companion state benchmark measures a whole x86-64 step. It imports
registers, runs one observed `INC RAX` and exports the registers on every
iteration. It checks the block PC, size and call count, plus all exported
state after the warmup and after 30,000 measured steps. It runs separately
so a pure execution result never includes the cost of transferring a frame.

```sh
cmake --build build-perf --target bench_x86_state --parallel
build-perf/bench_x86_state
```

- `gpr-step` transfers the 16 integer registers, RIP and RFLAGS.
- `frame-step` also transfers FS and GS bases, 16 XMM registers, MXCSR,
  the x87 control, status, opcode, pointers, eight values and tag word.
- `frame-batch` transfers the same 51 registers with one write batch and
  one read batch per step.
- `frame-virtual` and `frame-paged` repeat that batch with the virtual TLB
  or a four-level x86-64 page table mapping code to a different physical page.
  No page table setup is timed.

The branch benchmark varies the number of distinct guest targets. Use it
to separate the cost of a frequently reused jump from a working set that
spans multiple executable pages.

```sh
cmake --build build-perf --target bench_x86_branches --parallel
build-perf/bench_x86_branches --list
build-perf/bench_x86_branches indirect-256 64
build-perf/bench_x86_branches spaced-256 64
build-perf/bench_x86_branches sum-8
build-perf/bench_x86_branches dispatch-256 64
```

Each site uses a 23-byte slot. The spaced and scattered workloads add 4,096
bytes between slots. The dispatch families keep one shared JMP EBX in the
first slot and start there. All unused bytes contain INT3. The sites form
a ring of 1, 8, 64, 256 or 1,024 targets. The warmup traverses the ring twice
and then takes 37 more steps. The timed run adds the same 37 steps to a
power of two, so it ends at the same site as the warmup. Each run checks PC,
four integer registers and all six arithmetic flags before reporting a row.

| Workload | Guest operations per site |
| --- | --- |
| indirect | Select the next target with MOV and CMOVZ around INC and DEC, then jump through the register. |
| spaced | Run the indirect ring with at least two targets. Every hop crosses a guest page and the offset changes on each page. |
| alternating | Alternate DEC ECX with DEC RCX in long mode or SUB ECX,1 in 32-bit mode. This needs at least two sites. |
| countdown | Increment an independent register, decrement ECX and follow JNZ. |
| sum | Add the current value of ECX to EAX before the decrement and branch. Check the sum modulo 2^32. |
| dispatch | Add the site number plus one to EAX, select the next site with MOV and CMOVZ around DEC, then jump to the shared JMP EBX. |
| scattered | Run the dispatch ring with at least two sites. Every site after the first is on its own guest page. |

Countdown and sum run 2^24 + 37 steps. Register jumps run 2^19 + 37.
A dispatched step executes the site and the shared jump, six instructions.
The two conditional families execute an additional JMP on the final step.
The instruction count describes the guest program. A translator that combines
multiple updates can execute far fewer host operations, so keep individual
families visible when comparing results.

All three executables support `--list` and the comparison tool below.
Each line is CSV without a header, ordered as
`mode_bits,workload,guest_instructions,wall_ns,thread_cpu_ns`.
Divide guest instructions by nanoseconds for billions of guest instructions per
second. The CPU clock excludes time descheduled. Compare both clocks, especially
on shared hosts. Use the same CPU affinity, build options and inputs, alternate
the run order, and compare medians from multiple runs.

| Workload | Timed work |
| --- | --- |
| create-step, create-observed | Open, map, initialize, execute one ADD, verify and close 192 fresh engines. The observed variant registers a block callback on each engine. |
| cold-linear, cold-branches, cold-memory | First execution of 8,192 groups of integer operations, with forward jumps over traps or with RAM accesses in the latter two cases |
| cold-traced, cold-observed | First execution of the linear integer or RAM program with the same observers as traced or observed-memory |
| integer, wide-integer | Dependent add, XOR and rotate loop with 32-bit or 64-bit operands |
| conditional | A data-dependent branch inside the loop |
| ascending | Add and XOR using an increasing index compared with a live register bound |
| unsigned-bound, signed-bound | Ascending loop with unsigned JB or a reversed signed comparison and JG |
| extend | Ascending loop that sign-extends a byte register and zero-extends a word register |
| count-shift | Ascending loop that rotates and shifts by CL, with the counter as the count |
| select | Ascending loop that keeps a running maximum with CMOVA and stores the comparison with SETA |
| byte-update | Change the bytes of a 16 KiB circular buffer in place with XOR by a byte register that changes, as a decryption stub does |
| switch-traced | short-switch with a basic-block callback: four programs that each end at an address of their own, run in turn |
| loop-update | byte-update with the LOOP instruction in place of DEC and JNZ, as hand-written stubs end their loops |
| flush-traced | short-traced with uc_ctl_flush_tb in front of every run, as a caller does that cannot tell whether its code has changed |
| signed-count | Integer loop terminating with DEC and JG on a positive count |
| cold-jumps | First execution of cold-branches with a callback at each executed instruction |
| limit-program, limit-memory | Run short-program and short-memory with a four-instruction budget and no reachable exit address |
| short-observed | Repeat short-memory with the same six observers as observed-memory |
| cold-hook, short-hook | Run cold-memory or short-memory with a page-bounded read and write observer |
| short-traced | Repeat short-program with one callback per instruction |
| slice-stop | Repeat short-observed with an open-ended exit and stop in the callback before an extra INC. Check the stop events separately from executed instructions |
| memory, wide-memory | Read, update and write a single word in RAM |
| stream | Update a circular 16 KiB buffer with scaled indexing |
| array-sum, array-update | Sum a circular array or add a changing value to its elements using memory-source or memory-destination arithmetic |
| cold-alu, short-alu, step-alu | Add a memory source and update it in place with XOR, then rotate and increment. Compare first use, repeated intervals and single stepping |
| calls, counted-calls | Direct call, register save and restore, arithmetic and return, with an exact instruction budget for counted-calls |
| distant-hook, local-hook | The memory loop with a read/write observer on a different page or the accessed page |
| counted, traced | Integer loop with an exact instruction limit or one callback per instruction |
| counted-memory, counted-array | Repeat memory and array-update with an exact instruction budget. Check the full RAM image and final registers |
| single-step, step-memory | Integer or memory loop with one start and one PC read per instruction |
| cold-mixed, mixed | Signed multiply, scaled LEA, logical shift and XOR in a linear program or steady-state loop |
| byte-table | Sum indexed bytes from a 16 KiB circular buffer |
| short-program | Start a four-instruction program 50,000 times, retaining state between starts |
| short-switch | Cycle through four page-aligned programs with distinct immediates for 50,000 starts, carrying both results between sites |
| short-memory | Start a four-instruction RAM update 50,000 times, retaining registers and data |
| pointer-chase | Follow dependent 32-bit indexes through a 16 KiB permutation, updating two checksums |
| pointer-chain | Chase one absolute pointer per iteration and verify carry stays set across the entire loop |
| pointer-ring | Follow absolute addresses through the same permutation, with each load providing the base of the next load |
| signed-branch | Use a signed register comparison to decide whether to execute a dependent ADD |
| cold-observed-alu, short-observed-alu | Run cold-alu or short-alu with six observers and check for two reads and one write per group |
| block-traced, counted-block | Integer loop with one basic-block callback per iteration, with an exact instruction budget for counted-block |
| counted-probes | Counted integer loop with a block callback, a code callback on one instruction per iteration, and interrupt and invalid instruction hooks |
| counted-observed | RAM loop with an exact instruction budget and all six observers from observed-memory |
| step-block | Single-step the integer loop with one block callback per instruction |
| step-observed | Single-step the RAM loop with all six observers from observed-memory |
| observed-memory | RAM loop with global instruction, read, write, invalid access, interrupt and invalid instruction hooks. Check each event count independently and reject any exception |
| vector | Packed SSE2 integer additions and XORs with independent checks for every lane |
| x87-arith, sse-arith | Scalar floating-point loops of add, multiply, subtract, add and an absolute value or square root, through x87 or SSE2. Exact by construction: the result must equal the iteration count |
| x87-transcendental | FSIN, FCOS, FPTAN, F2XM1, FYL2X and FPATAN of 0.75 in a loop, with a 64th of the usual iterations. The operand must come back unchanged |
| string-copy, string-fill | Copy 1 MiB with REP MOVSB or fill 1 MiB with REP STOSD |
| string-scan, string-compare | Find the last byte with REPNE SCASB or compare two 1 MiB buffers with REPE CMPSB until the last byte differs. Verify pointers, count, flags and both inputs |

The two create cases time the entire engine lifetime, including verification,
with no warmup. Report these separately from execution throughput.

All execution cases start with a fresh engine. Cold cases have no warmup. Other
cases run a 32-iteration warmup and reset their inputs. Steady-state loops
time one million iterations. Stepping uses 20,000 iterations. Each REP case
counts one architectural instruction. For those cases compare bytes per second
using the fixed transfer size. Only wide cases require 64-bit mode. The other
cases run in both 32-bit and 64-bit mode. The timed interval excludes setup,
reference computation, validation and teardown.

The benchmark checks the final PC, register results and complete data buffers.
Scalar programs also check the stack pointer, callback count and the defined
arithmetic flags at the end of execution. The bulk cases check both buffers. A
mismatch or API error terminates the process with a nonzero exit status. Discard
the entire sample if that happens. Timings are observations, never pass/fail
thresholds for unit tests.

## Comparing revisions

Build the same benchmark source against both Release libraries. Save a copy
of each executable before rebuilding. Use `--list` to see supported workloads
and guest widths. A second argument selects just one width, for example
`build-perf/bench_x86_throughput mixed 32`.

With Python 3.8 or newer, run the paired comparison from the source directory.

```sh
python3 tests/benchmarks/x86/compare.py --rounds 12 --cpu 4 --csv runs.csv \
  current=build-perf/bench_x86_throughput previous=/path/to/previous-bench
```

Pick an available logical CPU on Linux. Omit `--cpu` for platforms without
process affinity. The first binary supplies the workload list. Repeat
`--only NAME` to select a subset or `--exclude NAME` to omit specified cases.
Each sampled process runs one workload with its supported guest widths.
The script reverses each pair of rounds and rotates the starting engine.
A failed process, missing mode, instruction-count mismatch or nonpositive
time invalidates the comparison. The CSV is written only after all runs pass.

For each workload and width, the reported speedup divides the comparison
engine's median time by the first engine's median time. A value above one
favors the first engine. The geometric mean weights each mode and workload
pair equally. The two clocks are summarized independently. Review the raw
samples when differences are small or scheduling varies across runs.
