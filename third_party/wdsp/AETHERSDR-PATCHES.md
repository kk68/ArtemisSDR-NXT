# AetherSDR patches to WDSP 2.10

The source snapshot is pinned to TAPR/OpenHPSDR-wdsp commit
`b02d5bac675dd2f33ec2bab2b339f79a597c47dd` (`Release Version 2.10`).
AetherSDR carries two teardown fixes, two use-after-free fixes, one
right-channel fix and one added entry point in the otherwise exact
`Source/*.[ch]` snapshot:

1. `upstream/nbp.c`: `destroy_notchdb()` now frees the `notchdb` object after
   its member allocations.
2. `upstream/nurbs.c`: `destroy_nurbs()` now frees the `nurbs` object after its
   member allocations.
3. `upstream/fmd.c`: `SetRXAFMNCde()` tears down the de-emphasis impulse
   cache (`teardown_fcimp`) and then calls `build_fcimp()` without storing
   the result, so `exec_fcimp()` runs on the freed object. Any host that
   sets a receive filter length different from the FM demodulator's default
   crashes with a read of freed memory; AetherSDR does this on every
   `WdspChannel::open()` through `RXASetNC()`. Fixed by assigning the
   rebuilt cache to `a->pfcimp`. Upstream 2.10 bug, not yet reported.
4. `upstream/emph.c`: `SetTXAFMEmphNC()`, the same mistake on the transmit
   pre-emphasis stage. Same fix.
5. `upstream/nnr.c` / `upstream/RXA.c`: `SetRXANNRRun()` now calls
   `RXAbp1Check()` / `RXAbp1Set()` around its run change, and `RXAbp1Set()`
   counts a running NNR, exactly as anf.c, anr.c, emnr.c, amd.c and snb.c
   already do for their stages. Upstream 2.10 left the NNR out of the
   post-stage bandpass logic, so with NNR on and no sibling stage running the
   chain's Q channel stayed at the zero the net writes and the right audio
   channel went silent (or came back depending on what ANF/NB last did).
   Upstream 2.10 bug, not yet reported.
6. `upstream/channel.c` / `upstream/channel.h`: `FlushChannelNow()`, an
   AetherSDR addition used by the SunSDR transmit path (`WdspChannel::flush`).
   It takes both channel critical sections, flushes the I/O buffers, and runs
   `flush_main()` with `exec_bypass` set so the flush cannot race the DSP
   thread. Upstream has no synchronous flush; `flushChannel()` is the
   asynchronous thread-side one.

Without the first two, opening and closing one RX channel leaks one `notchdb`
object and two NURBS objects. `wdsp_channel_test` detects both
deterministically.

Dropped at the 2.10 refresh: the 2.00 patch to `cfir.c` (`cfir_impulse()`
leaked its transition table). Upstream 2.10 restructured the CFIR impulse
into `build_cfir_impulse()` / `teardown_cfir_impulse()`, which frees the table.

When refreshing WDSP, first check whether upstream contains equivalent frees.
If it does, drop the corresponding local patch. Otherwise reapply only these
minimal fixes and run the lifecycle test under AddressSanitizer on every supported
platform.
