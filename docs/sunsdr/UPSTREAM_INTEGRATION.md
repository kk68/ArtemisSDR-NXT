# Applying ArtemisSDR-NXT to a fresh AetherSDR release

Do not copy this working tree over a new checkout and do not resolve conflicts
with blanket `ours`/`theirs`. Use a reviewed commit-series rebase, immutable
backup, exported patches, and `range-diff`.

## Remotes and privacy

```bash
git remote add origin git@github.com:kk68/AetherSunSDR.git
git remote add aether-upstream https://github.com/aethersdr/AetherSDR.git
git remote set-url --push aether-upstream DISABLED
git fetch --all --tags --prune
gh repo view kk68/AetherSunSDR --json isPrivate,url
```

`isPrivate` must be `true`. Never push this fork to `aether-upstream`.

## Freeze old state and export a recovery patch

Use the exact old base recorded in `FEATURE_LEDGER.md` and explicitly select an
audited new release tag/commit:

```bash
old_base=586223dee0be201f8a4a2318562fe08e14e52b40
new_base=aether-upstream/main
old_head=origin/feature/sunsdr2dx-native
stamp=$(date +%Y%m%d-%H%M%S)

git branch "backup/sunsdr-before-upstream-$stamp" "$old_head"
git tag "sunsdr-pre-upstream-$stamp" "$old_head"
mkdir -p "../aethersunsdr-patches-$stamp"
git format-patch --binary --full-index \
  -o "../aethersunsdr-patches-$stamp" "$old_base..$old_head"
git diff --binary "$old_base..$old_head" \
  > "../aethersunsdr-patches-$stamp/AetherSunSDR-combined.patch"
```

The patch directory stays outside Git. The branch/tag makes the old product
recoverable even if integration is restarted.

## Rebase onto the new upstream

```bash
git switch -c "integration/aether-$stamp" "$old_head"
git rebase --rebase-merges --onto "$new_base" "$old_base"
```

For every conflict, inspect upstream, SunSDR, and ancestor versions. Preserve
upstream API/security/lifecycle changes and reapply SunSDR behavior at the new
abstraction boundary. Never restore an obsolete whole file merely to clear a
conflict.

Likely conflicts: `CMakeLists.txt`, `tests/tests.cmake`, `RadioModel`,
`SliceModel`, `MainWindow_*`, `SpectrumWidget`, `SpectrumOverlayMenu`,
`BandSettings`, `RadioStateMemory`, shared HL2/WDSP code, shaders, and DSP
dependencies. Conflicts inside SunSDR-only backend files require special review.

## Mandatory audit

```bash
git range-diff "$old_base..$old_head" "$new_base..HEAD"
git diff --check
git diff --name-status "$new_base..HEAD"
```

Every dropped/substantially rewritten commit needs an explanation in the
integration commit or ledger. Confirm all SunSDR tests remain registered.

## Build and validate

```powershell
.\rebuild-and-launch.ps1 -Target sunsdr_protocol_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_stream_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_transport_test -NoLaunch
.\rebuild-and-launch.ps1 -Target sunsdr_backend_test -NoLaunch
.\rebuild-and-launch.ps1 -Target fft_heat_map_test -NoLaunch
.\rebuild-and-launch.ps1 -Target bandstack_scoped_test -NoLaunch
.\rebuild-and-launch.ps1 -Target radio_state_memory_test -NoLaunch
.\rebuild-and-launch.ps1 -NoLaunch
```

Then perform RX-only hardware smoke: discovery/reconnect, five-minute audio,
all RX modes and representative filters, both antennas/front-end states,
in-range CPAN and both capture edges, repeated pan/zoom alignment, band changes,
and cold-start per-band restoration. Do not enable TX during upstream smoke.

## Promote and record

```bash
git push origin HEAD:feature/sunsdr2dx-native
git push origin HEAD:main
```

Update the ledger with the new exact upstream base, date, conflicts, tests, and
deferred work. Keep the backup tag through a successful live-RX session.

## Totally fresh clone recovery

```bash
git clone https://github.com/aethersdr/AetherSDR.git AetherSunSDR-fresh
cd AetherSunSDR-fresh
git switch --detach <new-release-tag-or-commit>
git switch -c feature/sunsdr2dx-native
git am --3way --keep-cr ../aethersunsdr-patches-*/0*.patch
```

This recovery route still requires the same `range-diff`, tests, and smoke
checklist before any private push.

## TX0--TX3 fork delta inventory

The offline SunSDR TX implementation is a product-fork delta relative to the
recorded upstream base. Preserve these groups as coherent changes during an
upstream rebase; do not enable physical transmit while resolving conflicts:

- `src/core/backends/sunsdr/SunSdrTxProtocol.*`,
  `SunSdrTxSessionController.*`, `SunSdrTxStream.*`, and `SunSdrTxDsp.*` own
  SunSDR command encoding, serialized TX state, wire conversion, and host TX
  modulation. They must remain below the radio seam.
- `SunSdrTxSimulationBackend.*` is the offline TX simulator family
  `sunsdr-tx-sim`; it cannot construct or use a network transport and stays
  structurally unable to reach a radio. The physical `sunsdr` family has TX
  implemented, tested, and functional (`canTransmit = true`); a rebase must
  preserve the serialized controller and the capability declaration.
- `IRadioBackend`, `RadioModel`, `TransmitModel`, CAT, rigctl, and TCI changes
  carry a keying-source identity into the one backend controller. A rebase must
  not reintroduce optimistic MOX state or a direct automation-to-wire path.
- `WdspChannel` and the vendored WDSP `FlushChannelNow` addition provide the
  synchronous session-boundary reset required before admitting modulation.
  Reconcile these carefully if upstream changes the WDSP wrapper or channel
  locking; retain execution bypass, both channel locks, flush, and restoration.
- `ConnectionPanel` exposes the explicitly opt-in offline simulator. Safe TX
  setpoints use `AppSettings`; active MOX, TUNE, PTT, and CW key state are never
  persisted or restored.
- `tests/sunsdr_tx_*` and the TX extensions in `sunsdr_backend_test` are the
  offline safety and spectral matrix. Keep their explicit registrations in
  `tests/tests.cmake`.
- `TX0_TX3_VERIFICATION.md` and `TX4_READINESS.md`
  are evidence and gate records, not a grant of RF authorization.

After any upstream rebase touching these groups, run all five
`sunsdr_tx_*_test` targets, `sunsdr_backend_test`, the strict test-registration
and engine-boundary checks, and a complete canonical Windows build. Repeat the
RX-only hardware smoke checklist above. TX4 remains a separate operator-gated
dummy-load certification, and no rebase may change the physical backend's
capability flag as a conflict-resolution convenience.
