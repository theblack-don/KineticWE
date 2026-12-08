# Emerge (scrolling layout): multi-monitor bleed — findings and fix design

Status: investigation + design note, branch `fix/emerge-monitor-bleed`. Line
numbers for files under `src/` and `autotests/` were verified at `a14c40805f`
("added Emerge Scrolling"), the `upstream/kineticwe-2.0` tip this branch is based
on. Claims source alone cannot settle are marked **[inferred]**.

## 1. Summary

With multiple outputs, Emerge windows appear on neighbouring outputs. The strip is
laid out beyond its own output edge — that is what makes it a scrolling layout —
and nothing in the compose or input path binds a window to the output it is tiled
on, so any tile rect overlapping a second output is painted and hit-tested there.

Two things make it visible: the straddler crop is re-widened by a minimum-extent
floor, so a "cropped" tile still overhangs by up to 5 % of the work area (§ 3 ①);
and park positions are computed only during a reflow, so a monitor added or moved
afterwards exposes them (§ 3 ②).

`docs/emerge.md:150-153` claims the lateral sweep makes bleed "impossible"; it
holds only for the configurations it evaluates, and the failures below sit outside
those cases.

## 2. Root mechanism

`WorkspaceScene::createStackingOrder()` (`src/scene/workspacescene.cpp:787-800`)
copies **every** visible `WindowItem` into `stacking_order`; the only filter is
`painted_delegate->shouldHideWindow()` (`:792`), an effects hook — nothing checks
which output a window belongs to or which output is being painted.

`painted_screen` is set once per view in `prePaint()` (`:529-534`) and cleared in
`postPaint()` (`:694-695`), so each pass knows its own output — but each pass then
clips **to its own output**, not to the window's origin: `paintSimpleScreen()`
intersects each item's device region with `viewport.deviceRect()` (`:752`) and the
item's scene rect (`:755`), and `paintWindow()` bails only when that region is
empty (`:820-824`). A rect overhanging a neighbour is therefore drawn there.

Bounded layouts cannot reach that state: `CustomTile::setRelativeGeometry()`
clamps to `[0,1]` (`src/tiles/customtile.cpp:61-73`) and `Tile::windowGeometry()`
clips to the output (`src/tiles/tile.cpp:187`). Emerge opts out through
`Tile::allowOffscreen()` (`src/tiles/tile.h:100-108`, set at
`src/tiles/emergelayoutengine.cpp:1114-1116`), so there the rule rests on
discipline (parking + cropping) alone.

Input follows the painted geometry: `Window::hitTest()`
(`src/window.cpp:346-357`) is purely geometric — decoration input region, then
surface input region, else `m_bufferGeometry.contains(point)` — and
`InputRedirection::findToplevel()` (`src/input.cpp:3475-3510`) walks the stacking
order calling it (`:3510`), so the leaked part is clickable and focusable.

`Window::output()` is not an ownership marker: it returns `m_output`
(`src/window.cpp:211-214`), set by `Workspace::rearrange()` from the frame-geometry
centre (`src/workspace.cpp:2429-2430`) — a straddler's centre may fall either side,
a parked window's centre below every output.

## 3. Ranked causes

### ① Straddler crop re-widened by the minimum extent — dominant, pre-existing

`EmergeLayoutEngine::setTileRect()` parks fully off-view tiles below the union
(`src/tiles/emergelayoutengine.cpp:414-417`), crops straddlers to the visible part
(`:419-431`: `extent += pos` for a negative position, `extent = 1.0 - pos` past
the trailing edge), then applies `qBound(MinColumnExtent, extent, qreal(1.0))`
(`:432`) with `MinColumnExtent = 0.05` (`:32`) **after** the crop, anchored at
`pos`. When the visible remainder is under 5 % — which includes `pos` close to 1.0
— the rect widens back to 5 % and its trailing edge crosses `1.0`: up to 5 % of
the work area, 96 px at 1920, painted on the neighbour. Only the trailing edge
leaks, since `pos` clamps to `0.0` on the leading side.

The crop path and floor predate the scrolling work (already at
`a14c40805f^:src/tiles/emergelayoutengine.cpp:338`); what changed is frequency.
Kweri is the default policy and gives unequal widths
(`src/tiling/tilingcontroller.cpp:415-416`), the fractional scroll modes (Lazy /
Centered / Grouped / OnOverflow) leave columns straddling by design (`:417-419`),
and sideways parking is on by default (`:412`) — a straddler is now normal, not an
edge case.

Related, same root: `Tile::windowGeometry()` (`src/tiles/tile.cpp:170-188`) picks
the right inset with `right() < 1.0 ? m_gapBetween / 2.0 : m_gapMargins.right()`
(`:177`), and a cropped straddler sits at exactly `right() == 1.0`, so the inset
flips from half a gap to the full outer margin — a 5 px narrowing with the shipped
defaults (`GapBetween = 10`, `GapRight = 10`,
`src/tiling/tilingcontroller.cpp:1271-1275`), a widening if the outer margin is
under half the gap. While scrolling that reads as the window shrinking or jumping
at the edge; the left edge behaves the same way via `:175`.

### ② No reflow on output topology or geometry change — second

Park positions exist only inside a reflow pass. `parkTile()` targets
`unionBottom + 1 + ParkMargin - gapBetween / 2`, `ParkMargin = 16`
(`src/tiles/emergelayoutengine.cpp:206-230`, constant `:49`), with `unionBottomPx()`
taking the maximum bottom edge over **all** outputs (`:186-204`); sideways
positions come from `sideParkIsClear()`, re-evaluated per reflow (`:307-349`, call
sites `:2404-2422`).

Nothing recomputes them when outputs change. The only wiring is
`Workspace::outputAdded -> TilingController::onOutputAdded`
(`src/workspace.cpp:324`), which only creates engines and applies gaps
(`src/tiling/tilingcontroller.cpp:529-548`). No connection from
`Workspace::outputsChanged` (`src/workspace.cpp:1596`) or
`LogicalOutput::geometryChanged()` (`src/core/output.h:458`), and `LayoutEngine`
has no output-change hook (`src/tiles/layoutengine.h:198` declares `reflow()`
only); no output signal is connected anywhere under `src/tiling` or `src/tiles`.
Hot-plugging a monitor below the strip, or moving one past the trailing edge, thus
makes previously off-screen parked rects land inside a real output; adding a
monitor to the right does not revisit ① either.

### ③ Peek band guard checks the wrong axis — narrow but wrong

The bottom peek band is guarded by `outputHasMonitorBelow()`
(`src/tiles/emergelayoutengine.cpp:2332-2337`, guard `:2335`, predicate
`:232-258`), a vertical test: another output starting at or below this one's
bottom edge and overlapping its horizontal span (`:251-253`). `peekColumn()` puts
the band at the far **cross** end — `top = 1.0 - peekFrac` (`:275`), cross extent
`1.0` (`:285`, `:301`) — so the stack hangs off that edge by `peekFrac`. On a
horizontal strip the cross axis is vertical and the guard matches; on a **vertical**
strip `makeRect()` maps cross to `x` (`:180-184`) and `outputCrossPx()` measures
width (`:171-178`), so the band hangs off the **right** edge, which
`outputHasMonitorBelow()` knows nothing about. Preconditions: vertical axis,
sideways parking off (it takes precedence, `:2329-2335`), peek on, an off-view
non-full-width column; **[inferred]** at most `peekFrac` (clamped to 0.4 at
`:2336`) of the cross extent leaks, as a partial-height strip.

### ④ `geometrychange` animates park/unpark across neighbours — transient

Enabled by default (`src/plugins/geometrychange/metadata.json:5`); on a
frame-geometry change it animates a translation and a scale from the old rect
(`src/plugins/geometrychange/geometrychange.cpp:139-162`) and forces blur on the
window meanwhile (`:146-150`). Only user move/resize is exempt (`:126-129`), so a
window travelling between a park position and a slot is animated across whatever
lies between.

### ⑤ Input follows the painted geometry

See § 2. Stopping the painting alone leaves the overhang clickable via
`findToplevel()` (`src/input.cpp:3510`), hover focus
(`src/tiling/tilingcontroller.cpp:2267`) and `windowAt()`
(`src/scripting/workspace_wrapper.cpp:391`).

### ⑥ Side peek lands inside the viewport when the outer gap exceeds the gap — cosmetic

`leadingPeek` / `trailingPeek` are `(outerGap - gapBetween / 2) / mainPx`
(`src/tiles/emergelayoutengine.cpp:2397-2402`) and the park cursor starts there
(`:2404`, `:2414`), i.e. inside the viewport; `windowGeometry()` trims another half
gap (`src/tiles/tile.cpp:175-178`), leaving a sliver of `outerGap - gapBetween`.
Intentional and documented (`docs/emerge.md:145-149`), same output, no bleed —
noted because the visible parked sliver is then a function of the gap settings.

## 4. Fix options

### A. Emerge-only geometry discipline (rejected as the full fix)

Drop the floor from the crop path only (`:432`, keeping it for column-width
bounds), fix the trailing-edge margin swap (`src/tiles/tile.cpp:177`) so a cropped
tile keeps the shared-edge inset, reflow Emerge engines on output changes. Cheap —
one file plus one `connect` — but not correct: window shadows and blur regions
extend past the frame geometry, so a window cropped *at* the edge still paints its
shadow on the neighbour; cropping resizes the client on every viewport step,
violating the layout's defining invariant (`docs/emerge.md:27-31`); and paint and
input still lack any notion of ownership, so ③, ④ and ⑤ need separate fixes.

### B. Per-window tiled output (chosen)

A window carries the output it is tiled on, and the compose and input paths
respect it:

1. **`Window::tiledOutput()` / `setTiledOutput()`** — `QPointer<LogicalOutput>`,
   null by default, so every existing path is unchanged.
2. **Set by the tiles that allow off-screen positions**, i.e. those that opt into
   `allowOffscreen`: assigned in `Tile::add()`, cleared in `Tile::remove()` and
   teardown, re-applied when `setAllowOffscreen()` changes. Bounded layouts never
   set the flag.
3. **`createStackingOrder()` skips** a window whose `tiledOutput()` is non-null and
   differs from `painted_screen`, but only when `painted_screen` is non-null: a pass
   without an owning output (offscreen, mirroring targets) must still see it.
4. **`hitTest()` rejects** points outside the tiled output's geometry before the
   decoration and surface tests, covering all four call sites at once.
5. **Emerge stops cropping straddlers** — real position and size are kept, the
   visible part cut by the output clip, so the strip invariant holds, clients stop
   being resized while scrolling, and ① plus its margin swap vanish.
6. **Emerge engines reflow on output change** — `Workspace::outputsChanged`
   (`src/workspace.cpp:1596`, emitted at the end of the output reconfiguration
   path) drives a reflow of every Emerge engine, covering add, remove and geometry
   changes; this is the ② fix.

Parking is kept for now (below the union, or sideways with the per-column sweep),
so the slide-in behaviour and the parking tests keep their meaning; removing
main-axis parking is future work tied to smooth panning (§ 7).

Risks: a stale `tiledOutput` hides a window entirely (paint *and* input), so it
must be cleared on tile removal, teardown and `allowOffscreen` changes
(`QPointer` covers output destruction); a straddler centred on the neighbour still
reports the neighbour through `Window::output()` (§ 2) for struts, blur hints and
scale, so call sites meaning "the layout's output" should prefer `tiledOutput()`;
and code iterating the stacking order instead of painting a view (thumbnails,
screenshots, screencasts) may omit a foreign-output window.

Follow-ups, after the initial fix:

1. **Xwayland input** — `X11Window::hitTest()` overrides `Window::hitTest()`;
   both now start with the shared `Window::isOutsideTiledOutput()` guard.
2. **Captures** — the paint skip applies only to a view that renders exactly one
   whole output (`SceneView::confinementOutput()`: the view's logical output, if
   its viewport matches that output's geometry within a pixel). Region and
   whole-desktop screenshots and screencasts render confined windows normally;
   per-output captures still match their output.
3. **Repaint filtering** — `Item` repaint scheduling skips views whose
   confinement output differs from the owning window's `tiledOutput()`, so
   neighbouring outputs no longer render empty frames for that damage.
   `setTiledOutput()` damages the window before and after the change, so the
   output it leaves is still repainted.
4. **Fullscreen** — without an explicitly requested output, a confined Wayland
   or X11 window fullscreens on its `tiledOutput()` rather than the output under
   its frame centre.

`Tile::remove()` and tile teardown also clear `tiledOutput` only when it still
names the tile's own output.

## 5. Test impact

`autotests/integration/tiling_emerge_test.cpp` at `a14c40805f`:

- **`testSecondOutputNoBleed`** (`:1044-1095`) centres the first column to a
  fractional offset (`:1087-1088`) and asserts no `moveResizeGeometry()` intersects
  the second output (`:1090-1094`) — it asserts *cropping*, as its comment at
  `:1085-1086` states. Under option B the straddler legitimately overlaps that
  output (it is not painted there), so the test must assert the confine contract:
  each window reports the first output as `tiledOutput()`, the straddler keeps the
  full column width, and only the off-view column stays off every output.
- **`testSideParkingFallsBackOnSecondOutput`** (`:1097-1145`) asserts the sweep
  rejects a sideways park and the column parks below the union (`:1137-1138`,
  `:1140-1144`). Still valid under B.
- **`testSideParking`** (`:708-739`) and **`testSideParkingPreservesStack`**
  (`:741-777`) assert absolute positions (`x + width <= 0`, `top < 1024`) for
  sideways parking and need rewriting as viewport-offset assertions if parking is
  replaced by smooth panning (`testSideParkingDisablesPeek`, `:779-`, covers the
  precedence rule at `src/tiles/emergelayoutengine.cpp:2329-2335`).
- Nothing covers ② or ③; `Test::setOutputConfig()` (used at `:1046-1049`) plus a
  reflow assertion would catch a stale park.

## 6. Needs a live multi-monitor session to confirm

- **Blur at the cut edge and mixed scale** — with the crop gone the visible part
  ends exactly at the boundary; whether blur/contrast samples past it, and how a
  window mostly over a differently scaled neighbour behaves, are visual questions.
- **Hot-plug timing** — that `outputsChanged` lands after the new output's geometry
  is final and its tile managers exist (the reflow walks `tileManager(output)`).
- **Panel / strut changes** — a work-area change may not emit `outputsChanged`
  **[inferred]**, leaving park positions and `unionBottomPx()` stale.
- **Animation clipping (④)** and **shadows beyond the frame rect**, the reason
  option A is incomplete; also hover focus over the overhang and effect paths that
  iterate the stacking order (§ 4 B, risks).

## 7. Future work: smooth 1:1 panning

Tiles are repositioned on a coalesced reflow today, which is why parking exists.
A 1:1 pan (viewport following the finger per frame) would remove the need to park
off-view columns on the main axis:

- Drive it from the raw delta: `SwipeGesture::progress` is
  `min(|delta| / 200, 1.0)` (`src/gestures.cpp:32-44`, `s_minimumDelta = 200` at
  `src/gestures.h:54`) and saturates after 200 px, while `deltaProgress` emits the
  unclamped accumulated delta (`src/gestures.cpp:213`).
- Move-only geometry updates during a pan: `Window::move()`
  (`src/window.cpp:3483-3493`) takes the `Move` branch of
  `XdgSurfaceWindow::moveResizeInternal()`, which cancels pending position
  configures and only calls `updateGeometry()` (`src/xdgshellwindow.cpp:262-288`),
  so no xdg configure is sent and a per-frame pan does not churn clients.
- Suppress the `geometrychange` animation while a pan runs, otherwise every frame
  becomes an animation start (④ at 60 Hz).
- Default to a 5-finger horizontal swipe: 3- and 4-finger horizontal swipes are
  registered for desktop switching (`src/virtualdesktops.cpp:811-814`), and no
  5-finger swipe is registered anywhere in the tree.
