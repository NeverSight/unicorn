# Testing in Unicorn

Unicorn focus on the testing to reduce bugs and ensure the expected behaviors. The `tests/` directory contains a few subdirectories for testing purposes.

- `unit/`: C unit tests since Unicorn 2.
- `regress/`: The regression tests written in Python and C, imported from Unicorn 1.
- `rust-tests/`: The tests written in rust.
- `fuzz/`: The fuzz drivers for OSS-Fuzz.
- `benchmarks/`: The benchmark suite imported from Unicorn 1.

## Contribution Guide

Generally, it is ideal to add new tests whenever a PR is made. `unit/` should be the first place for the new tests to go.
`test_mips_dsp_zero` checks MIPS32 packed DSP arithmetic, saturated absolute
values and left shifts with discarded or aliased GPR results in both byte orders.
Status.MX is enabled before comparing manual-derived DSPControl effects.
Separate disabled-DSP cases must still fault when the destination is `$zero`.

## x86 returns on Apple Silicon

Use a native arm64 Release build with the x86 guest and unit tests enabled.
Run the first check without instruction counting or a tracing hook: both
change how the guest reaches its first indirect exit. The test checks the
return PC, stack and registers before and after linking the destination.

```sh
./build/test_x86_page_links test_return_to_until
ctest --test-dir build -C Release --output-on-failure \
  -R '^(test_x86(_page_links|_rings|_exit_reuse|_live_code_write)?|test_nested_run|test_run_end_blocks)$'
```

The wider checks also cover dropped blocks, stop locations and returning
from a callback that ran or translated more guest code.
