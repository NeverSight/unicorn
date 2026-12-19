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

Each line is CSV without a header, ordered as
`mode_bits,workload,guest_instructions,wall_ns,thread_cpu_ns`.
Divide guest instructions by nanoseconds for billions of guest instructions per
second. The CPU clock excludes time descheduled. Compare both clocks, especially
on shared hosts. Use the same CPU affinity, build options and inputs, alternate
the run order, and compare medians from multiple runs.

| Workload | Timed work |
| --- | --- |
| cold-linear, cold-branches, cold-memory | First execution of 8,192 groups of integer operations, with forward jumps over traps or with RAM accesses in the latter two cases |
| integer, wide-integer | Dependent add, XOR and rotate loop with 32-bit or 64-bit operands |
| conditional | A data-dependent branch inside the loop |
| memory, wide-memory | Read, update and write a single word in RAM |
| stream | Update a circular 16 KiB buffer with scaled indexing |
| calls | Direct call, register save and restore, arithmetic and return |
| distant-hook, local-hook | The memory loop with a read/write observer on a different page or the accessed page |
| counted, traced | Integer loop with an exact instruction limit or one callback per instruction |
| single-step, step-memory | Integer or memory loop with one start and one PC read per instruction |

Every case starts with a fresh engine. Steady-state cases run a 32-iteration
warmup, reset the inputs and time one million iterations. Stepping uses 20,000
iterations. Only wide cases require 64-bit mode. The other cases run in both
32-bit and 64-bit mode. The timed interval excludes setup, reference
computation, validation and teardown.

The benchmark checks the final PC, registers, stack pointer, the complete data
buffer, callback count and the flags produced by the last loop decrement. A
mismatch or API error terminates the process with a nonzero exit status. Discard
the entire sample if that happens. Timings are observations, never pass/fail
thresholds for unit tests.
