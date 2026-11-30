# Mini waterfall — narrow tuning history

Design record for the mini-pan as shipped.

A small ±2/±5/±10 kHz rolling waterfall around the active VFO, living in the
applet panel and floatable into its own window — usable when the main
panadapter is hidden (Minimal Mode) or alongside contest-logging software.

---

## 1. It is a view, not a radio object

The mini-pan **creates nothing on the radio**. It re-slices the FFT frames the
active slice's panadapter is already streaming down to a ±5 or ±10 kHz window
around that slice's passband.

No dedicated panadapter, no slice. That is the whole architecture, and it is
what makes the feature free to open: no pan slot consumed against
`maxPanadapters()`, nothing to leak if the app exits uncleanly, no phantom
slice, no interaction with the active-pan lane, and nothing to re-establish
across a reconnect.

The data path is one pure function — `src/gui/MiniPanReslice.h`,
`resliceWindow()` — fed from `panFeedSpectrumReady` in
`MainWindow_Session.cpp` and rendered by `MiniPanScope`. This follows
ArtemisSDR-Next's `SlicePanafallControl`: the compact display reads the cached
spectrum source rather than competing for or depending on the main waterfall
transport, then builds its own rolling rows. The helper resamples the
sub-range around the VFO into a fixed-width output, interpolating between
source bins (so a narrow main pan upsamples smoothly rather than stair-stepping)
and padding with the frame's own floor outside the pan's edges (so the
frequency axis stays honest instead of smearing edge data across the gap).

### It centres on the passband, not the carrier

The window is centred on the middle of the receive filter —
`MiniPan::passbandCenterOffsetHz(filterLow, filterHigh)` above the carrier.

On a single-sideband mode the carrier sits at the *edge* of the passband (USB
100..2800 Hz), so a carrier-centred view pushed everything the operator is
listening to into one half of an already narrow scope and spent the other half
on the sideband the filter throws away. Symmetric filters — AM, FM, and CW
filters that straddle the carrier — give an offset of 0 and are unchanged.

Two consumers share that one helper, which is why it lives next to the re-slice
rather than in either of them:

| Consumer | Uses it for |
|---|---|
| `MainWindow::feedMiniPanFromPanFrame` | the centre of the window it cuts out of the frame |
| `MiniPanScope::paintEvent` | placing the passband wash and the carrier hairline |

Two copies would let the waterfall and the chrome disagree about which frequency is
in the middle.

The hairline still marks the **carrier**, and the readout still shows it — so on
SSB the hairline sits off to one side against the edge of the wash, exactly as
it reads on the main pan. A filter wider than the span can push the carrier out
of view; the hairline is then not drawn at all, rather than clamped to the edge
where it would name a frequency it is not on.

### The trade: resolution follows the main pan

Because the bins come from the main pan, the useful detail is the **main pan's**
bin width — `panSpan / panXpixels` — not anything the mini-pan controls:

| Main pan span | bin width @ ~2800 px | real bins across ±5 kHz |
|---|---|---|
| 48 kHz | ~17 Hz | ~580 |
| 200 kHz | ~71 Hz | ~140 |
| 2 MHz | ~714 Hz | ~14 |

At ordinary operating spans this is ample. Zoomed right out each row goes
visibly coarse — the window is upsampled from a handful of real bins.

An earlier draft of this plan proposed the opposite architecture: a **dedicated
narrow radio pan** (`display panafall create` at 10 kHz), whose resolution would
be independent of the main pan's zoom. That was implemented and rejected in
review (#4562). The resolution win was real but the cost was not acceptable:
the second pan consumed a slot, the FLEX firmware auto-created a slice on it
that had to be chased down and removed, it competed for the active-pan lane, it
survived on the radio after quit and came back as an orphan pan on the next
launch, and it had to be specially re-adopted across every reconnect (#4566).
Every defect found in that PR traced back to owning a radio object. A view that
owns nothing cannot have any of them.

### Appearance follows the main waterfall

The mini display uses the main pan's exact waterfall transfer rather than
inventing a second palette:

| Display control | How it reaches the mini-pan |
|---|---|
| FFT AVG | radio-side pan property (`display pan set … average=`) — already in the bins |
| FFT FPS | radio-side (`requestPanDisplayRates`) — frames arrive at that rate |
| FFT Floor + FFT Scale | mirrored from the widget's `refLevel()` / `dynamicRange()` |
| Waterfall scheme | sampled from the source `SpectrumWidget` through `waterfallPalette()`; dBm is normalized once in the compact scope |

The first two need no code at all — re-slicing the same pan's frames carries
them. The rest are pulled per frame in `feedMiniPanFromPanFrame` rather than
wired signal-by-signal: the reads are plain members, the scope's setters are
change-gated, and pulling cannot drift out of sync or miss a control nobody
remembered to connect.

The vertical window is the **widget's** `refLevel()` / `dynamicRange()`, not
the pan's `min_dbm`/`max_dbm`. FFT Floor slides `refLevel` client-side
(`applyNoiseFloorAutoAdjust`) and only pushes a damped, thresholded dBm range
to the radio afterwards — so mirroring the model tracks a lagging echo rather
than the scale the main pan is drawing with, and the floor slider appears to do
nothing in the mini-pan. `PanadapterModel::minDbm()/maxDbm()` is the fallback
for a pan with no applet in the stack.

For native-IQ backends, the scope does not run an independent level detector.
`SpectrumWidget` publishes the complete palette-index row produced by the main
waterfall after its visual AGC, peak-preserving reduction, level transfer, and
palette encoding. `MainWindow` frequency-crops that row to the MINI span with
nearest-column sampling, because interpolating final palette indices invents
intermediate colours and blurs signal edges. The scope therefore retains only
exact source indices. Its backing image has a constant height
from the first frame, so every update advances retained rows by exactly one
line instead of re-scaling the accumulated history. Flex retains its existing
FFT fallback because its waterfall arrives through a different wire path.
Empty input at hide, disconnect, or feed teardown clears the history so stale
RF is never shown in a later session.

Only the chrome the main pan has no equivalent of — the passband band, carrier
hairline, and ±span labels — stays on theme tokens.

---

## 2. It is an applet, not a View-menu window

`MainWindow::toggleMinimalMode` strips the title bar to heartbeat + logo +
restore/feature buttons — **there is no menu bar in Minimal Mode**, which is
precisely when the operator wants a narrow scope. The applet panel, by contrast,
is reparented into the central layout and shown: it *is* the Minimal Mode UI.

So the mini-pan is an applet (`MPAN`, tray button `MINI`, off by default) and
there is no View-menu entry point.

Riding the container framework also means the window behaviour is inherited
rather than hand-rolled — float-out into a top-level window (so it still floats
over a logging app), always-on-top (#2430), geometry persistence and
close==hide are all `ContainerWidget` / `FloatingContainerWindow`, driven from
the standard `ContainerTitleBar`.

---

## 3. Components

| Component | File | Notes |
|---|---|---|
| Applet shell | `src/gui/MiniPanApplet.{h,cpp}` | Frequency readout + scope + span context menu. Holds no radio/slice references. |
| Scope render | `src/gui/MiniPanScope.{h,cpp}` | Rolling waterfall, carrier hairline, passband band, ±span labels. |
| Re-slice | `src/gui/MiniPanReslice.h` | Pure function; unit-tested without a radio or a widget. |
| Settings | `src/core/MiniPanSettings.{h,cpp}` | One nested `MiniPan` object (Principle V). |
| Glue | `MainWindow.cpp`, `MainWindow_Session.cpp` | Feed, and centre/passband from the followed VFO. |

`SpectrumWidget` is deliberately not reused: it exposes no way to strip its
overlay menu, dBm strip, and time controls, so the compact waterfall keeps its
own focused renderer.

---

## 4. Feed lifecycle

The applet's own `showEvent`/`hideEvent` drive `feedWanted(bool)`. That single
hook catches every way the tile can come and go — tray toggle, container close
button, float, dock, layout apply — and MainWindow starts or stops consuming
frames on it. A hidden applet costs nothing per frame, and because nothing
radio-side is created or destroyed there is no state to get out of sync.

Carrier and passband come from the active slice (`frequencyChanged`,
`filterChanged`), rebound on active-slice change. Because the view is centred on
the passband, a filter change moves the window as well as the shading — the feed
re-derives the centre from the same slice on the next frame, so the waterfall and the
chrome cannot disagree. All of it is local: nothing is sent to the radio, so
tuning needs no debounce.

---

## 5. Persistence

Only the ±2/±5/±10 kHz span is feature-owned, and it lives as one nested `MiniPan`
object in `AppSettings` per Constitution Principle V — never flat keys. The
accessor validates it, so a hand-edited value can only ever be one of the two
spans the menu offers.

Geometry, visibility and always-on-top belong to the container framework, which
already owns them for every applet; keeping copies here would be a second
source of truth for the same window.

Nothing the radio owns is persisted (Principle III).

---

## 6. Testing

`tests/mini_pan_widget_test.cpp`, offscreen:

- the re-slice mapping — a signal at the VFO lands dead centre (an off-by-one
  here would put a signal at a frequency it is not on), a window outside the
  pan reads as floor rather than clamped edge data, a straddling window pads
  the outside half, and degenerate inputs return empty;
- the passband centring — the offset itself (SSB either way, symmetric filters
  unchanged, hidden passband falls back to the carrier) and the render it drives
  (the wash lands symmetric about the middle, the hairline leaves the middle to
  stay on the carrier);
- rolling history, palette mirroring, and clean history flush on empty input;
- the show/hide feed lifecycle, exact edges;
- span persistence, including that the radio-echo path does not overwrite the
  operator's stored choice, and that the config is one object with no flat keys.

Geometry, float/dock and always-on-top are not covered here — that behaviour is
the container framework's, and `container_widget_test` / `container_manager_test`
own it.
