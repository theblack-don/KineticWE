/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KWin Tiling Fork

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "emergelayoutengine.h"

#include "customtile.h"
#include "core/output.h"
#include "tilemanager.h"
#include "tiling/tilingcontroller.h"
#include "window.h"
#include "workspace.h"

#include "input.h"

#include <QtMath>

#include <QDebug>
#include <QAction>

#include <algorithm>
#include <utility>

namespace KWin
{

namespace
{
constexpr qreal MinColumnExtent = 0.05;
constexpr qreal MinCrossShare = 0.02;
constexpr qreal MinWeight = 0.1;
constexpr qreal MaxWeight = 10.0;
constexpr qreal DefaultWeight = 1.0;
/// At most this many off-view columns show in the bottom peek band. The nearest
/// ones to the viewport are chosen; any further down the strip stay parked so
/// the band can never crowd into unreadable slivers.
constexpr int MaxPeekedColumns = 2;

/// One-pixel tolerance expressed in relative units, matching PlasmaZones'
/// preset-cycle allowance for fractional-scale rounding.
constexpr qreal PresetEpsilon = 0.001;

/// Distance a parked window sits below the union of all outputs. Small on
/// purpose: just past the bottom-most monitor keeps coordinates sane for KWin
/// while still landing in a region that belongs to no monitor.
constexpr qreal ParkMargin = 16.0;

/// The nearest entry of @p presets to @p fraction, or @p fallback when empty.
qreal nearestPreset(const QList<qreal> &presets, qreal fraction, qreal fallback = 0.5)
{
    if (presets.isEmpty()) {
        return fallback;
    }
    int best = 0;
    for (int i = 1; i < presets.size(); ++i) {
        if (qAbs(presets.at(i) - fraction) < qAbs(presets.at(best) - fraction)) {
            best = i;
        }
    }
    return presets.at(best);
}

/// The preset index a cycle press lands on: strictly wider (forward) or
/// narrower (backward) than @p current, wrapping at the ends by EXTENT rather
/// than by list position (a user-typed list need not be in size order).
int cyclePresetIndexByExtent(const QList<qreal> &presets, qreal current, int delta)
{
    if (presets.isEmpty()) {
        return -1;
    }
    const bool forward = delta >= 0;
    int best = -1;
    qreal bestValue = 0;
    int wrap = -1;
    qreal wrapValue = 0;
    for (int i = 0; i < presets.size(); ++i) {
        const qreal value = presets.at(i);
        if (forward) {
            if (current + PresetEpsilon < value && (best < 0 || value < bestValue)) {
                best = i;
                bestValue = value;
            }
            if (wrap < 0 || value < wrapValue) {
                wrap = i;
                wrapValue = value;
            }
        } else {
            if (value + PresetEpsilon < current && (best < 0 || value > bestValue)) {
                best = i;
                bestValue = value;
            }
            if (wrap < 0 || value > wrapValue) {
                wrap = i;
                wrapValue = value;
            }
        }
    }
    return best >= 0 ? best : wrap;
}
} // namespace

EmergeLayoutEngine::EmergeLayoutEngine(QObject *parent)
    : LayoutEngine(parent)
{
}

EmergeLayoutEngine::~EmergeLayoutEngine() = default;

void EmergeLayoutEngine::attach(RootTile *root)
{
    m_root = root;
    if (!m_root) {
        return;
    }

    // Take full ownership of the root tile: remove any pre-existing default
    // layout children so they cannot fight the strip's geometry, and make the
    // root a plain floating container the engine drives directly.
    const QList<Tile *> existingChildren = m_root->childTiles();
    for (Tile *child : existingChildren) {
        if (CustomTile *custom = qobject_cast<CustomTile *>(child)) {
            m_root->destroyChild(custom);
        }
    }
    m_root->setLayoutDirection(Tile::LayoutDirection::Floating);
    m_root->setRelativeGeometry(RectF(0, 0, 1, 1));

    // Resolve the strip direction now so the first window's anchor maths uses
    // the right orientation (reflow would otherwise only correct it later).
    m_axis = effectiveAxis();

    m_columns.clear();
    m_activeColumnIdx = -1;
    m_nextColumnId = 1;
    m_viewAnchor = 0.0;
    m_returnTo = {};
}

// ── Geometry helpers ────────────────────────────────────────────────────────

Qt::Orientation EmergeLayoutEngine::effectiveAxis() const
{
    if (m_axisSetting == 1) {
        return Qt::Horizontal;
    }
    if (m_axisSetting == 2) {
        return Qt::Vertical;
    }
    if (!m_root) {
        return Qt::Horizontal;
    }
    const RectF geom = m_root->manager()->output()->geometryF();
    return geom.width() >= geom.height() ? Qt::Horizontal : Qt::Vertical;
}

qreal EmergeLayoutEngine::outputMainPx() const
{
    if (!m_root) {
        return 0.0;
    }
    const RectF geom = m_root->manager()->output()->geometryF();
    // Resolve the orientation directly: early lifecycle paths (the first
    // addWindow, openColumnAt, scrollerOffsetFor) run before the reflow that
    // refreshes m_axis, and must still agree with the min/max helpers.
    return effectiveAxis() == Qt::Horizontal ? geom.width() : geom.height();
}

qreal EmergeLayoutEngine::outputCrossPx() const
{
    if (!m_root) {
        return 0.0;
    }
    const RectF geom = m_root->manager()->output()->geometryF();
    return effectiveAxis() == Qt::Horizontal ? geom.height() : geom.width();
}

RectF EmergeLayoutEngine::makeRect(qreal mainPos, qreal crossPos, qreal mainExtent, qreal crossExtent) const
{
    return m_axis == Qt::Horizontal ? RectF(mainPos, crossPos, mainExtent, crossExtent)
                                    : RectF(crossPos, mainPos, crossExtent, mainExtent);
}

int EmergeLayoutEngine::unionBottomPx() const
{
    if (!m_root) {
        return 0;
    }
    // The strip's own client area is the floor, so even a single-output session
    // (or a degenerate output list) still parks below the working screen.
    const RectF own = workspace()->clientArea(MaximizeArea, m_root->manager()->output());
    int bottom = qRound(own.y() + own.height());
    const auto outputs = workspace()->outputs();
    for (LogicalOutput *output : outputs) {
        if (!output) {
            continue;
        }
        const RectF geometry = output->geometryF();
        bottom = qMax(bottom, qRound(geometry.y() + geometry.height()));
    }
    return bottom;
}

void EmergeLayoutEngine::parkTile(CustomTile *leaf, qreal mainExtent, qreal crossExtent, int unionBottom)
{
    if (!leaf || !m_root) {
        return;
    }
    // A parked tile is off every output and must never take hover focus.
    leaf->setPeeked(false);
    const RectF area = workspace()->clientArea(MaximizeArea, m_root->manager()->output());
    if (area.width() <= 0.0 || area.height() <= 0.0) {
        return;
    }

    const qreal width = (m_axis == Qt::Horizontal ? mainExtent : crossExtent) * area.width();
    const qreal height = (m_axis == Qt::Horizontal ? crossExtent : mainExtent) * area.height();

    // Just below the union of every output — a region that belongs to no monitor,
    // so KWin cannot draw the window on a neighbour regardless of the monitor
    // topology. windowGeometry() adds half the between-tile gap to the top edge,
    // so fold that back out here: otherwise a large configured gap could pull the
    // parked rect onto a screen.
    const qreal parkTop = unionBottom + 1.0 + ParkMargin - m_root->gapBetween() / 2.0;
    const qreal relY = (parkTop - area.y()) / area.height();

    leaf->setRelativeGeometry(RectF(0.0, relY, width / area.width(), height / area.height()));
}

bool EmergeLayoutEngine::outputHasMonitorBelow() const
{
    if (!m_root) {
        return false;
    }
    LogicalOutput *self = m_root->manager()->output();
    if (!self) {
        return false;
    }
    const RectF own = self->geometryF();
    const qreal ownBottom = own.y() + own.height();
    const auto outputs = workspace()->outputs();
    for (LogicalOutput *output : outputs) {
        if (!output || output == self) {
            continue;
        }
        const RectF geom = output->geometryF();
        // A monitor whose top edge is at/under our bottom and which overlaps our
        // horizontal span would render the part of the peek that hangs below.
        if (geom.y() + 1.0 >= ownBottom
            && geom.x() < own.x() + own.width()
            && geom.x() + geom.width() > own.x()) {
            return true;
        }
    }
    return false;
}

void EmergeLayoutEngine::peekColumn(int columnIndex, qreal mainPos, qreal mainExtent, qreal peekFrac,
                                    int unionBottom)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size() || peekFrac <= 0.0) {
        return;
    }
    EmergeColumn &col = m_columns[columnIndex];
    if (col.tiles.isEmpty()) {
        return;
    }

    // The column keeps its full cross layout; the whole stack is shifted down so
    // only its top `peekFrac` sits inside the work area and the rest runs off the
    // bottom edge. The leaves are off-screen tiles, so the below-output part is
    // allowed; on a monitor directly below peeking is suppressed entirely.
    const qreal top = 1.0 - peekFrac;
    if (col.display == EmergeColumnDisplay::Tabbed) {
        const int active = qBound(0, col.activeTileIdx, int(col.tiles.size()) - 1);
        for (int ti = 0; ti < col.tiles.size(); ++ti) {
            CustomTile *leaf = col.tiles.at(ti).leaf;
            if (!leaf) {
                continue;
            }
            if (ti == active) {
                leaf->setPeeked(true);
                leaf->setRelativeGeometry(makeRect(mainPos, top, mainExtent, 1.0));
            } else {
                parkTile(leaf, mainExtent, 1.0, unionBottom);
            }
        }
        return;
    }

    QList<qreal> heights;
    resolveCrossExtents(col, heights);
    qreal cross = top;
    for (int ti = 0; ti < col.tiles.size(); ++ti) {
        CustomTile *leaf = col.tiles.at(ti).leaf;
        const qreal height = heights.value(ti, 1.0);
        if (leaf) {
            leaf->setPeeked(true);
            leaf->setRelativeGeometry(makeRect(mainPos, cross, mainExtent, height));
        }
        cross += height;
    }
}

bool EmergeLayoutEngine::sideParkIsClear(Qt::Edge side, qreal parkMainPos, qreal mainExtent) const
{
    if (!m_root) {
        return false;
    }
    LogicalOutput *self = m_root->manager()->output();
    if (!self) {
        return false;
    }
    const RectF area = workspace()->clientArea(MaximizeArea, self);
    if (area.width() <= 0.0 || area.height() <= 0.0) {
        return false;
    }

    // Sweep the whole region from the viewport edge to the parked rect (and
    // the rect itself) across the full cross extent, so the check is
    // conservative about a neighbouring monitor along the strip axis.
    const bool horizontal = effectiveAxis() == Qt::Horizontal;
    const bool leading = side == Qt::LeftEdge || side == Qt::TopEdge;
    const qreal from = leading ? parkMainPos : 1.0;
    const qreal to = leading ? 0.0 : parkMainPos + mainExtent;
    const qreal lowRel = qMin(from, to);
    const qreal highRel = qMax(from, to);

    RectF swept;
    if (horizontal) {
        swept = RectF(area.x() + lowRel * area.width(), area.y(),
                      (highRel - lowRel) * area.width(), area.height());
    } else {
        swept = RectF(area.x(), area.y() + lowRel * area.height(),
                      area.width(), (highRel - lowRel) * area.height());
    }

    const auto outputs = workspace()->outputs();
    for (LogicalOutput *output : outputs) {
        if (!output || output == self) {
            continue;
        }
        if (output->geometryF().intersects(swept)) {
            return false;
        }
    }
    return true;
}

void EmergeLayoutEngine::parkColumnSideways(int columnIndex, qreal parkMainPos, qreal mainExtent,
                                            qreal crossScale)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }
    EmergeColumn &col = m_columns[columnIndex];
    if (col.tiles.isEmpty()) {
        return;
    }

    // A side-peeked column keeps a sliver inside the work area; flag those
    // tiles as peeked so hovering the sliver cannot steal focus. Locked
    // full-width columns may side-peek too, but never into the tiled area.
    const bool visible = parkMainPos + mainExtent > 0.0 && parkMainPos < 1.0;

    if (col.display == EmergeColumnDisplay::Tabbed) {
        const int active = qBound(0, col.activeTileIdx, int(col.tiles.size()) - 1);
        for (int ti = 0; ti < col.tiles.size(); ++ti) {
            CustomTile *leaf = col.tiles.at(ti).leaf;
            if (!leaf) {
                continue;
            }
            if (ti == active) {
                leaf->setPeeked(visible);
                leaf->setRelativeGeometry(makeRect(parkMainPos, 0.0, mainExtent, crossScale));
            } else {
                parkTile(leaf, mainExtent, crossScale, unionBottomPx());
            }
        }
        return;
    }

    // Keep the column's own cross layout so it slides in from the side as a
    // whole instead of collapsing to a single tile.
    QList<qreal> heights;
    resolveCrossExtents(col, heights);
    qreal cross = 0.0;
    for (int ti = 0; ti < col.tiles.size(); ++ti) {
        CustomTile *leaf = col.tiles.at(ti).leaf;
        const qreal height = heights.value(ti, 1.0) * crossScale;
        if (leaf) {
            leaf->setPeeked(visible);
            leaf->setRelativeGeometry(makeRect(parkMainPos, cross, mainExtent, height));
        }
        cross += height;
    }
}

bool EmergeLayoutEngine::mainOverhangHitsOtherOutput(bool leading, qreal mainPos, qreal mainExtent) const
{
    if (!m_root) {
        return false;
    }
    LogicalOutput *self = m_root->manager()->output();
    if (!self) {
        return false;
    }
    const RectF area = workspace()->clientArea(MaximizeArea, self);
    if (area.width() <= 0.0 || area.height() <= 0.0) {
        return false;
    }

    // Probe only the overhang band, across the full cross axis: an output that
    // touches this one along the other axis cannot be reached by the overhang.
    const bool horizontal = m_axis == Qt::Horizontal;
    const qreal mainStart = horizontal ? area.x() : area.y();
    const qreal mainSize = horizontal ? area.width() : area.height();
    qreal bandStart = 0.0;
    qreal bandExtent = 0.0;
    if (leading) {
        if (mainPos >= 0.0) {
            return false;
        }
        bandStart = mainStart + mainPos * mainSize;
        bandExtent = -mainPos * mainSize;
    } else {
        if (mainPos + mainExtent <= 1.0) {
            return false;
        }
        bandStart = mainStart + mainSize;
        bandExtent = (mainPos + mainExtent - 1.0) * mainSize;
    }
    if (bandExtent <= 0.0) {
        return false;
    }
    const RectF band = horizontal
        ? RectF(bandStart, area.y(), bandExtent, area.height())
        : RectF(area.x(), bandStart, area.width(), bandExtent);

    const auto outputs = workspace()->outputs();
    for (LogicalOutput *output : outputs) {
        if (!output || output == self) {
            continue;
        }
        if (output->geometryF().intersects(band)) {
            return true;
        }
    }
    return false;
}

void EmergeLayoutEngine::setTileRect(CustomTile *leaf, qreal mainPos, qreal crossPos, qreal mainExtent,
                                     qreal crossExtent, int unionBottom)
{
    if (!leaf) {
        return;
    }

    // A normally-visible tile is never a peek.
    leaf->setPeeked(false);

    // Fully outside the viewport: park below every output. A rect left at
    // main >= 1 (or entirely below 0) would land on the neighbouring monitor,
    // which is exactly the multi-monitor bleed this avoids.
    if (mainPos + mainExtent <= 0.0 || mainPos >= 1.0) {
        parkTile(leaf, mainExtent, crossExtent, unionBottom);
        return;
    }

    // Partially visible: the cross axis is left alone so stacked tiles keep
    // their shares. With EmergeKeepWindowSize the tile keeps its true main rect
    // and slides off the output, clipped at the screen edge; only an overhang
    // whose band would reach another output is cropped, on that side alone.
    qreal pos = mainPos;
    qreal extent = mainExtent;
    bool croppedForOutput = false;
    if (!m_keepWindowSize) {
        // Historical behaviour: crop both overhangs to the visible part.
        if (pos < 0.0) {
            extent += pos; // pos is negative — drop the off-screen overhang
            pos = 0.0;
        }
        if (pos + extent > 1.0) {
            extent = 1.0 - pos;
        }
    } else {
        if (pos < 0.0 && mainOverhangHitsOtherOutput(true, mainPos, mainExtent)) {
            extent += pos;
            pos = 0.0;
            croppedForOutput = true;
        }
        if (pos + extent > 1.0 && mainOverhangHitsOtherOutput(false, pos, extent)) {
            extent = 1.0 - pos;
            croppedForOutput = true;
        }
    }
    extent = qBound(MinColumnExtent, extent, qreal(1.0));

    // setRelativeGeometry() widens a too-narrow tile to the tile minimum, which
    // would push the sliver back across the cut edge; park it instead.
    if (croppedForOutput) {
        const qreal minMain = m_axis == Qt::Horizontal ? leaf->minimumSize().width()
                                                       : leaf->minimumSize().height();
        if (extent < minMain) {
            parkTile(leaf, mainExtent, crossExtent, unionBottom);
            return;
        }
    }

    leaf->setRelativeGeometry(makeRect(pos, crossPos, extent, crossExtent));
}

bool EmergeLayoutEngine::isKweriPolicy() const
{
    return m_columnPolicy == ColumnPolicy::Kweri;
}

qreal EmergeLayoutEngine::mainAxisTrimPx() const
{
    if (!m_root) {
        return 0.0;
    }
    if (m_columns.size() != 1) {
        // An interior column loses half a gap on each side; the outermost ones
        // lose less, so a full gap is a safe upper bound.
        return m_root->gapBetween();
    }
    const QMarginsF margins = m_root->gapMargins();
    return effectiveAxis() == Qt::Horizontal ? margins.left() + margins.right()
                                             : margins.top() + margins.bottom();
}

qreal EmergeLayoutEngine::columnMinExtentRel(const EmergeColumn &col) const
{
    const qreal mainPx = outputMainPx();
    if (mainPx <= 0.0) {
        return MinColumnExtent;
    }
    // The main axis is vertical on a vertical strip, so the window's relevant
    // dimension follows the strip orientation, not always its width.
    const bool horizontal = effectiveAxis() == Qt::Horizontal;
    // A column is sized by its most demanding window; stacked windows share the
    // same main extent.
    qreal minPx = 0.0;
    for (const EmergeTile &tile : col.tiles) {
        if (!tile.leaf) {
            continue;
        }
        for (Window *window : tile.leaf->windows()) {
            minPx = qMax(minPx, horizontal ? window->minSize().width() : window->minSize().height());
        }
    }
    // windowGeometry() trims the window inside the tile, so the extent must be
    // large enough to leave minPx after that trim.
    return qBound(MinColumnExtent, (minPx + mainAxisTrimPx()) / mainPx, qreal(1.0));
}

qreal EmergeLayoutEngine::columnMaxExtentRel(const EmergeColumn &col) const
{
    const qreal mainPx = outputMainPx();
    const qreal minRel = columnMinExtentRel(col);
    if (mainPx <= 0.0) {
        return 1.0;
    }
    const bool horizontal = effectiveAxis() == Qt::Horizontal;
    // The narrowest cap among the column's windows; a huge cap (INT_MAX, the
    // "no maximum" default) does not bound the column.
    qreal maxPx = -1.0;
    for (const EmergeTile &tile : col.tiles) {
        if (!tile.leaf) {
            continue;
        }
        for (Window *window : tile.leaf->windows()) {
            const qreal windowMax = horizontal ? window->maxSize().width() : window->maxSize().height();
            if (windowMax > 0.0 && windowMax < 1000000.0) {
                maxPx = maxPx < 0.0 ? windowMax : qMin(maxPx, windowMax);
            }
        }
    }
    if (maxPx < 0.0) {
        return 1.0;
    }
    // The window is trimmed inside the tile, so the extent may be larger than
    // maxPx by the trim and still honour the cap.
    return qBound(minRel, (maxPx + mainAxisTrimPx()) / mainPx, qreal(1.0));
}

qreal EmergeLayoutEngine::clampColumnExtent(int columnIndex, qreal extent) const
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return qBound(MinColumnExtent, extent, qreal(1.0));
    }
    const EmergeColumn &col = m_columns.at(columnIndex);
    if (!isKweriPolicy()) {
        return qBound(MinColumnExtent, extent, qreal(1.0));
    }
    return qBound(columnMinExtentRel(col), extent, columnMaxExtentRel(col));
}

qreal EmergeLayoutEngine::mainGapRel() const
{
    const qreal mainPx = outputMainPx();
    if (!m_root || mainPx <= 0.0) {
        return 0.0;
    }
    return qMax(qreal(0.0), m_root->gapBetween() / mainPx);
}

qreal EmergeLayoutEngine::resolveColumnExtentRel(const EmergeColumn &col) const
{
    if (col.width.fullWidth) {
        // A 100% app rule locks the column: always a full viewport, regardless
        // of policy or the window's declared maximum width.
        return 1.0;
    }
    qreal extent = resolveColumnExtentRel(col.width);
    if (!isKweriPolicy()) {
        return extent;
    }
    // Kweri keeps every column at its own width; only a lone, untouched column
    // may fill the view. Window minimum/maximum widths still bound it.
    if (m_columns.size() == 1 && m_maximizeSingleColumn && !col.width.userSet && !col.width.pinned) {
        extent = 1.0;
    }
    return qBound(columnMinExtentRel(col), extent, columnMaxExtentRel(col));
}

qreal EmergeLayoutEngine::resolveColumnExtentRel(const EmergeColumnWidth &width) const
{
    qreal extent = width.proportion;
    switch (width.kind) {
    case EmergeWidthKind::Proportion:
        extent = width.proportion;
        break;
    case EmergeWidthKind::Fixed: {
        const qreal mainPx = outputMainPx();
        extent = mainPx > 0.0 ? width.fixedPx / mainPx : 0.5;
        break;
    }
    case EmergeWidthKind::Preset:
        extent = nearestPreset(m_presetColumnWidths, width.presetFraction);
        break;
    }
    return qBound(MinColumnExtent, extent, qreal(1.0));
}

void EmergeLayoutEngine::resolveCrossExtents(const EmergeColumn &col, QList<qreal> &out) const
{
    // The minimum-size aware distribution is shared: a window never renders
    // smaller than its minimum under either width policy. Only the main-axis
    // (column width) rules differ between Emerge and Kweri.
    resolveCrossExtentsKweri(col, out);
}

void EmergeLayoutEngine::resolveCrossExtentsKweri(const EmergeColumn &col, QList<qreal> &out) const
{
    const int n = col.tiles.size();
    out.clear();
    out.resize(n);
    if (n <= 0) {
        return;
    }

    const qreal crossPx = outputCrossPx();
    const bool horizontal = effectiveAxis() == Qt::Horizontal;
    const qreal gapPx = m_root ? m_root->gapBetween() : 0.0;
    qreal outerStart = 0.0;
    qreal outerEnd = 0.0;
    if (m_root) {
        const QMarginsF margins = m_root->gapMargins();
        outerStart = horizontal ? margins.top() : margins.left();
        outerEnd = horizontal ? margins.bottom() : margins.right();
    }

    QList<qreal> minRel(n, MinCrossShare);
    QList<qreal> maxRel(n, 1.0);
    for (int i = 0; i < n; ++i) {
        // Tile::windowGeometry() already trims half a gap on every shared edge
        // and the outer margin on a screen edge, so the window's pixel bounds
        // must account for that trim before they become extents.
        qreal extra = gapPx;
        if (n == 1) {
            extra = outerStart + outerEnd;
        } else if (i == 0) {
            extra = outerStart + gapPx / 2.0;
        } else if (i == n - 1) {
            extra = outerEnd + gapPx / 2.0;
        }

        const EmergeTile &tile = col.tiles.at(i);
        if (!tile.leaf) {
            continue;
        }
        for (Window *window : tile.leaf->windows()) {
            if (crossPx > 0.0) {
                const qreal windowMin = horizontal ? window->minSize().height() : window->minSize().width();
                minRel[i] = qMax(minRel[i], (windowMin + extra) / crossPx);
            }
            const qreal windowMax = horizontal ? window->maxSize().height() : window->maxSize().width();
            if (windowMax > 0.0 && windowMax < 1000000.0 && crossPx > 0.0) {
                maxRel[i] = qMin(maxRel[i], (windowMax + extra) / crossPx);
            }
        }
        minRel[i] = qBound(MinCrossShare, minRel[i], qreal(1.0));
        maxRel[i] = qBound(minRel[i], maxRel[i], qreal(1.0));
    }

    QList<int> autos;
    qreal fixedTotal = 0.0;
    for (int i = 0; i < n; ++i) {
        const EmergeWindowHeight &height = col.tiles.at(i).height;
        switch (height.kind) {
        case EmergeHeightKind::Fixed:
            out[i] = crossPx > 0.0 ? qMax(qreal(0.0), height.fixedPx / crossPx) : 0.0;
            out[i] = qBound(minRel[i], out[i], maxRel[i]);
            fixedTotal += out[i];
            break;
        case EmergeHeightKind::Preset:
            out[i] = nearestPreset(m_presetWindowHeights, height.presetFraction);
            out[i] = qBound(minRel[i], out[i], maxRel[i]);
            fixedTotal += out[i];
            break;
        case EmergeHeightKind::Auto:
            out[i] = 0.0;
            autos.append(i);
            break;
        }
    }

    // Auto tiles share the full cross extent by weight; Tile::windowGeometry()
    // carves the gaps out of the tiles themselves, so no gap is reserved here.
    // A tile whose share lands below its minimum is pinned at the minimum and
    // the remainder is redistributed; the stack may then overflow, which
    // allowOffscreen permits.
    qreal pending = qMax(qreal(0.0), 1.0 - fixedTotal);
    while (!autos.isEmpty()) {
        qreal weightTotal = 0.0;
        for (int i : std::as_const(autos)) {
            weightTotal += qMax(qreal(0.0001), col.tiles.at(i).height.weight);
        }
        for (int i : std::as_const(autos)) {
            out[i] = pending * qMax(qreal(0.0001), col.tiles.at(i).height.weight) / weightTotal;
        }
        const QList<int> candidates = autos;
        bool promoted = false;
        for (int i : candidates) {
            if (out[i] + 1e-9 >= minRel[i]) {
                continue;
            }
            out[i] = minRel[i];
            pending = qMax(qreal(0.0), pending - minRel[i]);
            autos.removeAll(i);
            promoted = true;
        }
        if (!promoted) {
            break;
        }
    }

    for (int i = 0; i < n; ++i) {
        out[i] = qBound(minRel[i], out[i], maxRel[i]);
    }
}

qreal EmergeLayoutEngine::columnStripPos(int index) const
{
    qreal pos = 0.0;
    const int end = qBound(0, index, int(m_columns.size()));
    for (int i = 0; i < end; ++i) {
        const qreal extent = resolveColumnExtentRel(m_columns.at(i));
        if (extent > 0.0) {
            pos += extent;
        }
    }
    return pos;
}

qreal EmergeLayoutEngine::stripExtent() const
{
    qreal total = 0.0;
    for (const EmergeColumn &col : m_columns) {
        total += resolveColumnExtentRel(col);
    }
    return total;
}

qreal EmergeLayoutEngine::viewOffset() const
{
    if (m_activeColumnIdx < 0 || m_activeColumnIdx >= m_columns.size()) {
        return 0.0;
    }
    return columnStripPos(m_activeColumnIdx) - m_viewAnchor;
}

qreal EmergeLayoutEngine::clampViewOffset(qreal offset) const
{
    if (m_columns.isEmpty()) {
        return 0.0;
    }

    if (m_columns.size() == 1 && m_alwaysCenterSingleColumn) {
        return (resolveColumnExtentRel(m_columns.first()) - 1.0) / 2.0;
    }

    const qreal total = stripExtent();
    const bool centered = m_scrollMode == ScrollMode::Centered || m_scrollMode == ScrollMode::Grouped;
    qreal baseMin = 0.0;
    qreal baseMax = 0.0;

    if (!centered) {
        // Edge modes pin the strip to the viewport unless centring a grid that
        // already fits was requested.
        if (total <= 1.0) {
            baseMin = baseMax = m_centerGridWhenFits ? (total - 1.0) / 2.0 : 0.0;
        } else {
            baseMin = 0.0;
            baseMax = total - 1.0;
        }
    } else {
        // Centre modes allow the first and last columns to be centred, which
        // means a negative offset at the head and an offset past the strip tail.
        const qreal firstExtent = resolveColumnExtentRel(m_columns.first());
        const qreal lastExtent = resolveColumnExtentRel(m_columns.last());
        const qreal minOffset = (firstExtent - 1.0) / 2.0;
        const qreal maxOffset = total - (1.0 + lastExtent) / 2.0;
        if (maxOffset < minOffset) {
            baseMin = baseMax = (total - 1.0) / 2.0;
        } else {
            baseMin = minOffset;
            baseMax = maxOffset;
        }
    }

    // A full-width column the view is not on is a barrier: the viewport may sit
    // entirely before or entirely after it, never straddling it. One barrier
    // can push past the old strip-extent clamp; that is intentional.
    bool hasLeftBarrier = false;
    bool hasRightBarrier = false;
    qreal barrierMin = 0.0;
    qreal barrierMax = 0.0;
    if (m_activeColumnIdx >= 0 && m_activeColumnIdx < m_columns.size()) {
        for (int j = 0; j < m_columns.size(); ++j) {
            if (j == m_activeColumnIdx || !m_columns.at(j).width.fullWidth) {
                continue;
            }
            if (j < m_activeColumnIdx) {
                const qreal leftBarrier = columnStripPos(j) + 1.0;
                barrierMin = hasLeftBarrier ? qMax(barrierMin, leftBarrier) : leftBarrier;
                hasLeftBarrier = true;
            } else {
                const qreal rightBarrier = columnStripPos(j) - 1.0;
                barrierMax = hasRightBarrier ? qMin(barrierMax, rightBarrier) : rightBarrier;
                hasRightBarrier = true;
            }
        }
    }

    const qreal minOffset = hasLeftBarrier ? qMax(baseMin, barrierMin) : baseMin;
    const qreal maxOffset = hasRightBarrier ? qMin(baseMax, barrierMax) : baseMax;
    if (minOffset > maxOffset) {
        // A single blocked side returns its already base-clamped bound, so a
        // Centered/Grouped base limit stays stricter than the raw barrier.
        if (hasLeftBarrier && !hasRightBarrier) {
            return minOffset;
        }
        if (!hasLeftBarrier && hasRightBarrier) {
            return maxOffset;
        }
        // Both sides are blocked; the gap is narrower than a viewport, so pick
        // whichever bound the requested offset is nearest to.
        return qAbs(offset - minOffset) <= qAbs(offset - maxOffset) ? minOffset : maxOffset;
    }
    return qBound(minOffset, offset, maxOffset);
}

qreal EmergeLayoutEngine::lazyOffsetFor(int targetIdx, int prevIdx, qreal oldViewOffset) const
{
    if (targetIdx < 0 || targetIdx >= m_columns.size()) {
        return oldViewOffset;
    }

    const qreal colMain = resolveColumnExtentRel(m_columns.at(targetIdx));
    const qreal activePos = columnStripPos(targetIdx);

    // Scroll the minimum so the focused column is fully visible, pinning it to
    // the edge it entered from.
    qreal pos = activePos - oldViewOffset;
    if (colMain >= 1.0) {
        pos = (prevIdx >= 0 && targetIdx < prevIdx) ? 1.0 - colMain : 0.0;
    } else if (pos < 0.0) {
        pos = 0.0;
    } else if (pos + colMain > 1.0) {
        pos = 1.0 - colMain;
    }
    return activePos - pos;
}

qreal EmergeLayoutEngine::centeredOffsetFor(int targetIdx) const
{
    if (targetIdx < 0 || targetIdx >= m_columns.size()) {
        return 0.0;
    }
    return columnStripPos(targetIdx) + resolveColumnExtentRel(m_columns.at(targetIdx)) / 2.0 - 0.5;
}

void EmergeLayoutEngine::expandGroup(int targetIdx, int &first, int &last) const
{
    if (targetIdx < 0 || targetIdx >= m_columns.size()) {
        first = last = -1;
        return;
    }

    first = last = targetIdx;
    qreal rangeWidth = resolveColumnExtentRel(m_columns.at(targetIdx));
    const qreal gap = mainGapRel();
    const qreal viewCenter = viewOffset() + 0.5;

    while (true) {
        int pick = -1;
        qreal pickDistance = 0.0;
        const auto consider = [&](int index) {
            if (index < 0 || index >= m_columns.size()) {
                return;
            }
            const qreal extent = resolveColumnExtentRel(m_columns.at(index));
            if (rangeWidth + gap + extent > 1.0 + 1e-9) {
                return;
            }
            const qreal distance = qAbs(columnStripPos(index) + extent / 2.0 - viewCenter);
            if (pick < 0 || distance < pickDistance) {
                pick = index;
                pickDistance = distance;
            }
        };
        // Grow toward the viewport centre first so the group stays balanced.
        consider(first - 1);
        consider(last + 1);
        if (pick < 0) {
            break;
        }
        if (pick < first) {
            first = pick;
        } else {
            last = pick;
        }
        rangeWidth += gap + resolveColumnExtentRel(m_columns.at(pick));
    }
}

qreal EmergeLayoutEngine::groupedOffsetFor(int targetIdx) const
{
    int first = targetIdx;
    int last = targetIdx;
    expandGroup(targetIdx, first, last);
    if (first < 0 || last < first) {
        return 0.0;
    }
    const qreal rangeStart = columnStripPos(first);
    const qreal rangeEnd = columnStripPos(last) + resolveColumnExtentRel(m_columns.at(last));
    return (rangeStart + rangeEnd) / 2.0 - 0.5;
}

qreal EmergeLayoutEngine::onOverflowOffsetFor(int targetIdx, int prevIdx, qreal oldViewOffset) const
{
    if (prevIdx < 0) {
        return lazyOffsetFor(targetIdx, prevIdx, oldViewOffset);
    }
    // The neighbour focus came from decides whether the pair still fits.
    const int sourceIdx = targetIdx > prevIdx ? targetIdx - 1 : targetIdx + 1;
    if (sourceIdx < 0 || sourceIdx >= m_columns.size() || sourceIdx == targetIdx) {
        return lazyOffsetFor(targetIdx, prevIdx, oldViewOffset);
    }
    const qreal gap = mainGapRel();
    const qreal span = resolveColumnExtentRel(m_columns.at(sourceIdx)) + gap
        + resolveColumnExtentRel(m_columns.at(targetIdx));
    if (span <= 1.0 - 2.0 * gap) {
        return lazyOffsetFor(targetIdx, prevIdx, oldViewOffset);
    }
    return centeredOffsetFor(targetIdx);
}

qreal EmergeLayoutEngine::scrollerOffsetFor(int targetIdx, int prevIdx, qreal oldViewOffset) const
{
    switch (m_scrollMode) {
    case ScrollMode::Centered:
        return centeredOffsetFor(targetIdx);
    case ScrollMode::Grouped:
        return groupedOffsetFor(targetIdx);
    case ScrollMode::OnOverflow:
        return onOverflowOffsetFor(targetIdx, prevIdx, oldViewOffset);
    case ScrollMode::Lazy:
    default:
        return lazyOffsetFor(targetIdx, prevIdx, oldViewOffset);
    }
}

qreal EmergeLayoutEngine::fitColumnInView(int index) const
{
    if (index < 0 || index >= m_columns.size()) {
        return viewOffset();
    }
    const qreal view = viewOffset();
    const qreal pos = columnStripPos(index);
    const qreal extent = resolveColumnExtentRel(m_columns.at(index));
    if (extent >= 1.0) {
        return pos;
    }
    const qreal left = pos - view;
    const qreal right = left + extent;
    if (left < 0.0 && right > 1.0) {
        const qreal leftDelta = view - pos;
        const qreal rightDelta = pos + extent - (view + 1.0);
        return leftDelta <= rightDelta ? pos : pos + extent - 1.0;
    }
    if (left < 0.0) {
        return pos;
    }
    if (right > 1.0) {
        return pos + extent - 1.0;
    }
    return view;
}

bool EmergeLayoutEngine::keepsViewOffset() const
{
    if (m_scrollMode == ScrollMode::Centered || m_scrollMode == ScrollMode::Grouped) {
        return false;
    }
    return !m_centerGridWhenFits;
}

void EmergeLayoutEngine::updateViewForWidthChange(int columnIndex, qreal oldViewOffset)
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return;
    }
    // Make viewOffset() report the pre-change view for the column being
    // resized, so fitColumnInView() and the grouped expander see the view the
    // user had before the width changed.
    m_activeColumnIdx = columnIndex;
    m_viewAnchor = columnStripPos(columnIndex) - oldViewOffset;
    // A lazy view stays put unless the new width pushed the column out; the
    // centring modes re-run their scroller instead.
    const qreal offset = keepsViewOffset() ? fitColumnInView(columnIndex)
                                           : scrollerOffsetFor(columnIndex, columnIndex, oldViewOffset);
    m_viewAnchor = columnStripPos(columnIndex) - clampViewOffset(offset);
}

qreal EmergeLayoutEngine::clampedAnchorFor(int columnIndex, qreal anchor) const
{
    if (columnIndex < 0 || columnIndex >= m_columns.size()) {
        return 0.0;
    }
    return columnStripPos(columnIndex) - clampViewOffset(columnStripPos(columnIndex) - anchor);
}

void EmergeLayoutEngine::setActiveColumn(int newIndex)
{
    if (newIndex < 0 || newIndex >= m_columns.size() || newIndex == m_activeColumnIdx) {
        return;
    }
    const int prevIdx = m_activeColumnIdx;
    // Captured BEFORE the switch: viewOffset() is derived from the OLD active.
    const qreal oldViewOffset = viewOffset();
    // Computed before the switch too, so Grouped's expansion sees the view the
    // user is scrolling away from.
    const qreal rawOffset = scrollerOffsetFor(newIndex, prevIdx, oldViewOffset);
    m_activeColumnIdx = newIndex;
    // Clamp after the switch: the full-width barriers are relative to the
    // column being focused, not the one being left behind.
    m_viewAnchor = columnStripPos(newIndex) - clampViewOffset(rawOffset);
    // Only the open path re-arms a return target.
    m_returnTo = {};
}

int EmergeLayoutEngine::indexOfColumnId(quint64 id) const
{
    if (id == 0) {
        return -1;
    }
    for (int i = 0; i < m_columns.size(); ++i) {
        if (m_columns.at(i).id == id) {
            return i;
        }
    }
    return -1;
}

void EmergeLayoutEngine::openColumnAt(int index, int previousIdx, qreal oldViewOffset)
{
    if (index < 0 || index >= m_columns.size()) {
        return;
    }
    const quint64 previousId = (previousIdx >= 0 && previousIdx < m_columns.size())
        ? m_columns.at(previousIdx).id
        : 0;
    setActiveColumn(index);
    if (previousId != 0 && index == previousIdx + 1) {
        m_returnTo = {previousId, oldViewOffset};
    }
}

// ── Lookups ─────────────────────────────────────────────────────────────────

int EmergeLayoutEngine::columnOfWindow(Window *window) const
{
    for (int c = 0; c < m_columns.size(); ++c) {
        const EmergeColumn &col = m_columns.at(c);
        for (const EmergeTile &tile : col.tiles) {
            if (tile.leaf && tile.leaf->windows().contains(window)) {
                return c;
            }
        }
    }
    return -1;
}

int EmergeLayoutEngine::tileIndexOfWindow(Window *window) const
{
    const int c = columnOfWindow(window);
    if (c < 0) {
        return -1;
    }
    const EmergeColumn &col = m_columns.at(c);
    for (int ti = 0; ti < col.tiles.size(); ++ti) {
        if (col.tiles.at(ti).leaf && col.tiles.at(ti).leaf->windows().contains(window)) {
            return ti;
        }
    }
    return -1;
}

int EmergeLayoutEngine::totalLeafCount() const
{
    int count = 0;
    for (const EmergeColumn &col : m_columns) {
        count += col.tiles.size();
    }
    return count;
}

std::optional<qreal> EmergeLayoutEngine::appWidthFraction(const Window *window) const
{
    if (!window || m_appWidthRules.isEmpty()) {
        return std::nullopt;
    }
    const QString windowClass = window->resourceClass().trimmed().toLower();
    if (windowClass.isEmpty()) {
        return std::nullopt;
    }
    const auto it = m_appWidthRules.constFind(windowClass);
    if (it == m_appWidthRules.constEnd()) {
        return std::nullopt;
    }
    return it.value();
}

void EmergeLayoutEngine::focusWindow(Window *window)
{
    if (m_columns.isEmpty() || !window) {
        return;
    }
    const int column = columnOfWindow(window);
    if (column < 0) {
        return; // focus is outside the strip (a floating window)
    }

    bool changed = false;
    const int tile = tileIndexOfWindow(window);
    if (tile >= 0 && m_columns[column].activeTileIdx != tile) {
        // Track the focused tile so a Tabbed column shows the focused window.
        m_columns[column].activeTileIdx = tile;
        changed = true;
    }
    if (column != m_activeColumnIdx) {
        // setActiveColumn() scrolls the view so the newly focused column is fully
        // visible; the previous column keeps its width and is simply pushed aside.
        setActiveColumn(column);
        changed = true;
    }

    if (changed) {
        reflow();
    }
}

// ── Window lifecycle ────────────────────────────────────────────────────────

void EmergeLayoutEngine::addWindow(Window *window)
{
    if (!m_root) {
        return;
    }
    if (columnOfWindow(window) >= 0) {
        return;
    }

    const int prevActive = m_activeColumnIdx;
    const qreal oldViewOffset = viewOffset();

    CustomTile *leaf = m_root->createChildAt(RectF(0, 0, 1, 1), Tile::LayoutDirection::Floating, totalLeafCount());
    // The strip lives beyond the output edges; opt this tile out of the
    // on-screen clamp so off-view columns keep their true geometry.
    leaf->setAllowOffscreen(true);

    EmergeColumn column;
    column.id = m_nextColumnId++;
    EmergeTile tile;
    tile.leaf = leaf;
    column.tiles.append(tile);
    column.activeTileIdx = 0;
    column.display = m_tabbedByDefault ? EmergeColumnDisplay::Tabbed : EmergeColumnDisplay::Normal;

    if (const std::optional<qreal> fraction = appWidthFraction(window)) {
        const bool fullWidth = *fraction >= 1.0 - 1e-6;
        column.width.kind = EmergeWidthKind::Proportion;
        column.width.proportion = fullWidth ? 1.0 : *fraction;
        column.width.fullWidth = fullWidth;
        column.width.userSet = true;
        column.width.pinned = true;
        column.width.ruleOwned = true;
    } else if (isKweriPolicy()) {
        // Kweri columns keep the configured width instead of splitting the
        // viewport, so a lone column is not stretched unless asked to.
        column.width.proportion = m_defaultColumnExtent;
    }

    const int insertAt = (m_activeColumnIdx >= 0) ? qMin(m_activeColumnIdx + 1, int(m_columns.size()))
                                                  : 0;
    m_columns.insert(insertAt, column);

    if (!leaf->manage(window)) {
        qWarning() << "EmergeLayoutEngine: failed to manage window" << window->caption();
        m_columns.removeAt(insertAt);
        m_root->destroyChild(leaf);
        return;
    }

    // Emerge equalises column widths so the first window fills the full width
    // and subsequent windows split evenly; Kweri leaves every width alone.
    if (!isKweriPolicy()) {
        rebalanceColumnWidths();
    }

    ensureAxisShortcutRegistered();

    // Focus the new column (a fresh window is the one to look at), keeping the
    // previously focused column from drifting via the active-relative anchor.
    openColumnAt(insertAt, prevActive, oldViewOffset);
    reflow();
}

void EmergeLayoutEngine::removeWindow(Window *window)
{
    const int c = columnOfWindow(window);
    if (c < 0) {
        return;
    }
    const int ti = tileIndexOfWindow(window);
    if (ti < 0) {
        return;
    }

    CustomTile *leaf = m_columns[c].tiles.at(ti).leaf;
    if (leaf) {
        leaf->unmanage(window);
        m_root->destroyChild(leaf);
    }
    m_columns[c].tiles.removeAt(ti);

    if (m_columns[c].tiles.isEmpty()) {
        const quint64 leftId = c > 0 ? m_columns.at(c - 1).id : 0;
        const bool returnToLeft = m_activeColumnIdx == c && m_returnTo.columnId != 0
            && m_returnTo.columnId == leftId;
        m_columns.removeAt(c);
        if (m_columns.isEmpty()) {
            m_activeColumnIdx = -1;
            m_viewAnchor = 0.0;
        } else if (returnToLeft) {
            // Closing a column that was opened to the right of the remembered
            // one returns the view to where it was before the open.
            m_activeColumnIdx = c - 1;
            m_viewAnchor = columnStripPos(m_activeColumnIdx) - clampViewOffset(m_returnTo.viewOffset);
            m_returnTo = {};
            if (Window *target = primaryWindow()) {
                workspace()->activateWindow(target);
            }
        } else {
            if (m_activeColumnIdx >= m_columns.size()) {
                m_activeColumnIdx = m_columns.size() - 1;
            } else if (m_activeColumnIdx > c) {
                m_activeColumnIdx--;
            }
            // Re-clamp the view after the strip shortens. Without this a column
            // removed to the LEFT of the active one leaves the derived view
            // offset negative, so the survivors sit past the trailing edge and
            // an empty gap remains where the closed window was. Clamping slides
            // them over to fill it.
            m_viewAnchor = clampedAnchorFor(m_activeColumnIdx, m_viewAnchor);
        }
        if (m_returnTo.columnId != 0 && indexOfColumnId(m_returnTo.columnId) < 0) {
            m_returnTo = {};
        }
    } else if (m_columns[c].activeTileIdx >= m_columns[c].tiles.size()) {
        m_columns[c].activeTileIdx = m_columns[c].tiles.size() - 1;
    }

    // Emerge restores the full-width default as the strip shrinks; Kweri
    // columns keep their own width.
    if (!isKweriPolicy()) {
        rebalanceColumnWidths();
    }

    reflow();
}

void EmergeLayoutEngine::moveWindow(Window *window, int delta)
{
    if (delta == 0) {
        return;
    }
    const int sourceIdx = columnOfWindow(window);
    const int sourceTi = tileIndexOfWindow(window);
    if (sourceIdx < 0 || sourceTi < 0) {
        return;
    }

    // Find the target by walking the flat window list in the requested
    // direction — the same list swapInDirection() indexes into.
    const QList<Window *> ws = windows();
    const int from = ws.indexOf(window);
    if (from < 0) {
        return;
    }
    const int to = from + delta;
    if (to < 0 || to >= ws.size()) {
        return;
    }
    Window *target = ws.at(to);
    if (!target || target == window) {
        return;
    }
    const int targetIdx = columnOfWindow(target);
    const int targetTi = tileIndexOfWindow(target);
    if (targetIdx < 0 || targetTi < 0) {
        return;
    }

    // Hold the viewport still across the swap. The anchor is active-relative, so
    // letting it follow the active window into its new column would scroll the
    // view with it and make the swap look like nothing happened; keeping the view
    // offset fixed is what makes the two windows visibly exchange slots (and lets
    // the geometry animation show it).
    const qreal oldViewOffset = viewOffset();

    if (sourceIdx == targetIdx) {
        // Same column: swap the two tiles within the stack.
        m_columns[sourceIdx].tiles.swapItemsAt(sourceTi, targetTi);
    } else {
        // Different columns: swap the columns, then follow the active window.
        qSwap(m_columns[sourceIdx], m_columns[targetIdx]);
        if (m_activeColumnIdx == sourceIdx) {
            m_activeColumnIdx = targetIdx;
        } else if (m_activeColumnIdx == targetIdx) {
            m_activeColumnIdx = sourceIdx;
        }
    }

    if (m_activeColumnIdx >= 0 && m_activeColumnIdx < m_columns.size()) {
        m_viewAnchor = columnStripPos(m_activeColumnIdx) - oldViewOffset;
    }

    reflow();
}

void EmergeLayoutEngine::beginMoveWindow(Window *window)
{
    // Remember the leaf, not just the column: KWin detaches a dragged tiled
    // window from its tile on the first movement, so by drop time the window is
    // no longer findable by id — the (now empty) leaf is the only handle on
    // where it came from. The column/tile indices are kept alongside it so the
    // drop-zone path can slot the tile back into a column without searching.
    m_moveSourceLeaf.clear();
    m_moveSourceColumn = -1;
    m_moveSourceTile = -1;
    const int column = columnOfWindow(window);
    if (column < 0) {
        return;
    }
    const int tile = tileIndexOfWindow(window);
    if (tile >= 0) {
        m_moveSourceLeaf = m_columns[column].tiles.at(tile).leaf;
        m_moveSourceColumn = column;
        m_moveSourceTile = tile;
    }
}

bool EmergeLayoutEngine::endMoveWindow(Window *window, Window *target)
{
    QPointer<CustomTile> sourceLeaf = m_moveSourceLeaf;
    m_moveSourceLeaf.clear();
    m_moveSourceColumn = -1;
    m_moveSourceTile = -1;

    if (!sourceLeaf) {
        reflow();
        return false;
    }

    if (target && target != window) {
        const int targetColumn = columnOfWindow(target);
        const int targetTile = tileIndexOfWindow(target);
        if (targetColumn >= 0 && targetTile >= 0) {
            CustomTile *targetLeaf = m_columns[targetColumn].tiles.at(targetTile).leaf;
            if (targetLeaf && targetLeaf != sourceLeaf) {
                // Exchange the two windows between their leaves. The leaves stay
                // put; only their window membership moves, so a detached dragged
                // window is re-adopted rather than left homeless.
                const qreal oldViewOffset = viewOffset();
                targetLeaf->unmanage(target);
                targetLeaf->manage(window);
                sourceLeaf->manage(target);
                // Follow the dragged window to its new column, holding the
                // viewport still so the two windows visibly exchange slots.
                m_activeColumnIdx = targetColumn;
                if (m_activeColumnIdx >= 0 && m_activeColumnIdx < m_columns.size()) {
                    m_viewAnchor = columnStripPos(m_activeColumnIdx) - oldViewOffset;
                }
                m_returnTo = {};
                reflow();
                return true;
            }
        }
    }

    // No valid target (or dropped on its own slot): snap the dragged window
    // back into the leaf it came from.
    if (!sourceLeaf->windows().contains(window)) {
        sourceLeaf->manage(window);
    }
    reflow();
    return true;
}

bool EmergeLayoutEngine::insertWindow(Window *window, Window *target, DropZone zone)
{
    if (!window || !target || target == window) {
        return false;
    }

    // Locate the source tile: directly when the window is managed (e.g. just
    // adopted from another output), otherwise via beginMoveWindow() bookkeeping
    // (a real drag detaches the window from its tile).
    QPointer<CustomTile> sourceLeaf;
    int srcCol = -1;
    int srcTile = -1;
    if (const int c = columnOfWindow(window); c >= 0) {
        srcCol = c;
        srcTile = tileIndexOfWindow(window);
        if (srcTile >= 0) {
            sourceLeaf = m_columns[c].tiles.at(srcTile).leaf;
        }
    } else if (m_moveSourceLeaf) {
        sourceLeaf = m_moveSourceLeaf;
        srcCol = m_moveSourceColumn;
        srcTile = m_moveSourceTile;
    }

    if (!sourceLeaf) {
        m_moveSourceColumn = -1;
        m_moveSourceTile = -1;
        return false;
    }

    // The recorded indices are usually authoritative, but fall back to a search
    // in case an unrelated reflow moved the source tile mid-drag. Locating the
    // tile is what makes the insertion possible.
    const bool indicesValid = srcCol >= 0 && srcCol < m_columns.size() && srcTile >= 0
        && srcTile < m_columns[srcCol].tiles.size() && m_columns[srcCol].tiles.at(srcTile).leaf == sourceLeaf;
    if (!indicesValid) {
        bool found = false;
        for (int c = 0; c < m_columns.size() && !found; ++c) {
            for (int t = 0; t < m_columns[c].tiles.size(); ++t) {
                if (m_columns[c].tiles.at(t).leaf == sourceLeaf) {
                    srcCol = c;
                    srcTile = t;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            // Nothing to insert relative to; let the swap path at least restore
            // the window to its source slot (uses the still-set bookkeeping).
            return endMoveWindow(window, target);
        }
    }

    const int targetCol0 = columnOfWindow(target);
    const int targetTile0 = tileIndexOfWindow(target);
    if (targetCol0 < 0 || targetTile0 < 0) {
        // The target vanished mid-drag; restore the window to its source slot.
        m_moveSourceLeaf.clear();
        m_moveSourceColumn = -1;
        m_moveSourceTile = -1;
        if (!sourceLeaf->windows().contains(window)) {
            sourceLeaf->manage(window);
        }
        reflow();
        return true;
    }
    int targetCol = targetCol0;
    int targetTile = targetTile0;

    // Capture the pre-move view offset so the re-anchor below is relative to
    // where the strip already was; the drop then scrolls only as far as needed
    // to keep the target visible instead of lurching.
    const int prevActive = m_activeColumnIdx;
    const qreal oldViewOffset = viewOffset();

    if (zone == DropZone::Swap) {
        CustomTile *targetLeaf = m_columns[targetCol].tiles.at(targetTile).leaf;
        m_moveSourceLeaf.clear();
        m_moveSourceColumn = -1;
        m_moveSourceTile = -1;
        if (targetLeaf && targetLeaf != sourceLeaf) {
            // Exchange the two windows between their leaves; the leaves stay
            // put, so a detached dragged window is re-adopted rather than left
            // homeless.
            targetLeaf->unmanage(target);
            targetLeaf->manage(window);
            sourceLeaf->manage(target);
            m_activeColumnIdx = targetCol;
            m_viewAnchor = columnStripPos(m_activeColumnIdx) - oldViewOffset;
            m_returnTo = {};
        } else if (!sourceLeaf->windows().contains(window)) {
            sourceLeaf->manage(window);
        }
        reflow();
        return true;
    }

    if (zone == DropZone::InsertLeft || zone == DropZone::InsertRight) {
        // Left/Right: give the dragged tile its own new column on the requested
        // side of the target's column (a lone source column is simply moved).
        EmergeTile tile = m_columns[srcCol].tiles.takeAt(srcTile);
        if (m_columns[srcCol].activeTileIdx >= m_columns[srcCol].tiles.size()) {
            m_columns[srcCol].activeTileIdx = qMax(0, m_columns[srcCol].tiles.size() - 1);
        }
        if (m_columns[srcCol].tiles.isEmpty()) {
            m_columns.removeAt(srcCol);
            if (srcCol < targetCol) {
                targetCol -= 1;
            }
        }

        EmergeColumn column;
        column.id = m_nextColumnId++;
        column.tiles.append(tile);
        column.activeTileIdx = 0;
        column.width.proportion = m_defaultColumnExtent;
        const int insertCol = (zone == DropZone::InsertLeft) ? targetCol : targetCol + 1;
        m_columns.insert(insertCol, column);

        m_moveSourceLeaf.clear();
        m_moveSourceColumn = -1;
        m_moveSourceTile = -1;

        if (!sourceLeaf->windows().contains(window)) {
            sourceLeaf->manage(window);
        }
        const qreal offset = clampViewOffset(scrollerOffsetFor(insertCol, prevActive, oldViewOffset));
        m_activeColumnIdx = insertCol;
        m_viewAnchor = columnStripPos(insertCol) - offset;
        m_returnTo = {};
        reflow();
        return true;
    }

    // Above/Below: join the target's column. Detach the dragged tile (leaf +
    // height intent) from its source column.
    const bool cameFromLeft = srcCol < targetCol;
    EmergeTile tile = m_columns[srcCol].tiles.takeAt(srcTile);

    // Same-column reorder: removing the source shifted the target up.
    if (srcCol == targetCol && srcTile < targetTile) {
        targetTile -= 1;
    }

    if (m_columns[srcCol].tiles.isEmpty()) {
        m_columns.removeAt(srcCol);
        if (srcCol < targetCol) {
            targetCol -= 1;
        }
    } else if (m_columns[srcCol].activeTileIdx >= m_columns[srcCol].tiles.size()) {
        m_columns[srcCol].activeTileIdx = m_columns[srcCol].tiles.size() - 1;
    }

    const int insertTile = (zone == DropZone::InsertAbove) ? targetTile : targetTile + 1;
    m_columns[targetCol].tiles.insert(insertTile, tile);
    m_columns[targetCol].activeTileIdx = insertTile;

    // A real interactive drag detaches the window from its tile on the first
    // movement, so the leaf we just moved is usually empty. Re-adopt the window
    // so it snaps into its new slot instead of staying floating.
    if (!sourceLeaf->windows().contains(window)) {
        sourceLeaf->manage(window);
    }

    m_moveSourceLeaf.clear();
    m_moveSourceColumn = -1;
    m_moveSourceTile = -1;

    // Follow the dragged window into the target column. The scroll source is
    // the neighbour the window came from, which is what OnOverflow pairs with.
    const int sourceIdx = cameFromLeft ? targetCol - 1 : targetCol + 1;
    const qreal offset = clampViewOffset(scrollerOffsetFor(targetCol, sourceIdx, oldViewOffset));
    m_activeColumnIdx = targetCol;
    m_viewAnchor = columnStripPos(targetCol) - offset;
    m_returnTo = {};
    reflow();
    return true;
}

void EmergeLayoutEngine::rebalanceColumnWidths()
{
    // Kweri columns keep the width they were opened at; only Emerge re-derives
    // the balanced default as the strip's column count changes.
    if (isKweriPolicy()) {
        return;
    }
    const int n = m_columns.size();
    if (n <= 0) {
        return;
    }
    // A lone column fills the viewport; two split it evenly; from the third on
    // each is half the viewport so the strip overflows and the view scrolls.
    // Cycling changes a single column's width; nothing else is resized.
    const qreal defined = (n == 1) ? 1.0 : m_defaultColumnExtent;
    for (EmergeColumn &col : m_columns) {
        // A width the user set by hand (or an app rule pinned) persists across
        // window add/remove and focus changes; only never-touched columns pick
        // up the default again.
        if (col.width.pinned || col.width.userSet) {
            continue;
        }
        col.width = EmergeColumnWidth{};
        col.width.proportion = defined;
    }
    normalizeWidthsToFill();
}

void EmergeLayoutEngine::normalizeWidthsToFill()
{
    // Kweri deliberately leaves the strip narrower than the viewport: an
    // untouched first column is half-width, not a stretched full-width one.
    if (isKweriPolicy()) {
        return;
    }
    qreal total = 0.0;
    qreal pinnedTotal = 0.0;
    for (const EmergeColumn &col : m_columns) {
        const qreal extent = resolveColumnExtentRel(col);
        total += extent;
        if (col.width.pinned) {
            pinnedTotal += extent;
        }
    }
    if (total <= 0.0 || total >= 1.0) {
        return;
    }

    const bool hasPinned = pinnedTotal > 0.0;
    const qreal remaining = 1.0 - pinnedTotal;
    const qreal scalable = total - pinnedTotal;
    if (hasPinned && (remaining <= 0.0 || scalable <= 0.0)) {
        // Nothing unpinned to stretch, or no room left: keep the intentional gap.
        return;
    }
    // Pinned columns keep their explicit width; the rest are scaled up to fill
    // the screen. Without pinned columns every column shares the scale.
    const qreal scale = hasPinned ? remaining / scalable : 1.0 / total;
    for (EmergeColumn &col : m_columns) {
        if (col.width.pinned) {
            continue;
        }
        const qreal scaled = resolveColumnExtentRel(col) * scale;
        // Keep the user-set marker across the rescale, so a column that was
        // widened to fill the screen is not later treated as an untouched
        // default and reset underneath the user.
        const bool userSet = col.width.userSet;
        col.width = EmergeColumnWidth{};
        col.width.proportion = qBound(MinColumnExtent, scaled, qreal(1.0));
        col.width.userSet = userSet;
    }
}

void EmergeLayoutEngine::ensureAxisShortcutRegistered()
{
    if (m_wheelForwardAction) {
        return;
    }
    // Shift+Meta+scroll steps focus through the strip. Delegate to the
    // controller's keyboard focus path so the wheel and Meta+Left/Right share
    // one implementation and always target the active output/desktop, not
    // whichever engine happened to register this action first. The keyboard
    // path also activates before reflowing, which matters with
    // FocusFollowsMouse (see stepWheelFocus()).
    m_wheelForwardAction = new QAction(this);
    connect(m_wheelForwardAction.data(), &QAction::triggered, this, [this]() {
        stepWheelFocus(1);
    });
    auto *wheelBackAction = new QAction(this);
    connect(wheelBackAction, &QAction::triggered, this, [this]() {
        stepWheelFocus(-1);
    });
    // Shift+Meta+scroll — avoids conflict with the VirtualDesktopManager's
    // Meta+scroll desktop-switch shortcuts.
    input()->registerAxisShortcut(Qt::MetaModifier | Qt::ShiftModifier,
                                  PointerAxisDown, m_wheelForwardAction.data());
    input()->registerAxisShortcut(Qt::MetaModifier | Qt::ShiftModifier,
                                  PointerAxisUp, wheelBackAction);
}

void EmergeLayoutEngine::stepWheelFocus(int delta)
{
    // This action may belong to an engine on another output or desktop (every
    // Emerge engine registers the same axis shortcut), so resolve the active
    // strip at trigger time instead of acting on this instance.
    TilingController *controller = workspace()->tilingController();
    EmergeLayoutEngine *engine = controller ? controller->activeEmergeLayoutEngine() : nullptr;
    if (!engine) {
        return;
    }

    // Reuse the keyboard paths: they start from the actually focused window
    // and activate the target before the strip reflows. Reflowing first would
    // move windows under the stationary pointer and make FocusFollowsMouse
    // schedule a delayed focus for whatever landed under the cursor, undoing
    // the move.
    const bool forward = delta > 0;
    if (engine->axis() == Qt::Horizontal) {
        if (forward) {
            controller->focusRight();
        } else {
            controller->focusLeft();
        }
    } else {
        if (forward) {
            controller->focusDown();
        } else {
            controller->focusUp();
        }
    }
}

void EmergeLayoutEngine::cancelMoveWindow(Window *window)
{
    m_moveSourceLeaf.clear();
    m_moveSourceColumn = -1;
    m_moveSourceTile = -1;

    // The window is leaving this engine for another output/desktop. It may
    // still be tracked here (TilingController calls cancelMoveWindow BEFORE the
    // destination engine adopts it, so KWin has not necessarily detached it
    // yet), in which case take it out and close its column so the survivors fill
    // the gap. Otherwise KWin already detached it during the drag and left an
    // empty leaf/column behind, so prune that.
    if (columnOfWindow(window) >= 0) {
        removeWindow(window);
        return;
    }
    pruneEmptyLeaves();
}

void EmergeLayoutEngine::pruneEmptyLeaves()
{
    if (!m_root) {
        return;
    }

    bool changed = false;
    for (int c = m_columns.size() - 1; c >= 0; --c) {
        for (int ti = m_columns[c].tiles.size() - 1; ti >= 0; --ti) {
            CustomTile *leaf = m_columns[c].tiles.at(ti).leaf;
            if (leaf && !leaf->windows().isEmpty()) {
                continue;
            }
            if (leaf) {
                m_root->destroyChild(leaf);
            }
            m_columns[c].tiles.removeAt(ti);
            changed = true;
        }
        if (m_columns[c].tiles.isEmpty()) {
            m_columns.removeAt(c);
            changed = true;
        }
    }

    if (!changed) {
        return;
    }

    if (m_columns.isEmpty()) {
        m_activeColumnIdx = -1;
        m_viewAnchor = 0.0;
    } else if (m_activeColumnIdx >= m_columns.size()) {
        m_activeColumnIdx = m_columns.size() - 1;
        m_viewAnchor = clampedAnchorFor(m_activeColumnIdx, m_viewAnchor);
    }
    if (m_returnTo.columnId != 0 && indexOfColumnId(m_returnTo.columnId) < 0) {
        m_returnTo = {};
    }
    reflow();
}

void EmergeLayoutEngine::consumeWindow(Window *window)
{
    const int c = columnOfWindow(window);
    if (c < 0) {
        return;
    }
    const int ti = tileIndexOfWindow(window);
    if (ti < 0) {
        return;
    }

    // Prefer the column to the right; fall back to the left.
    int target = c + 1;
    if (target >= m_columns.size()) {
        target = c - 1;
    }
    if (target < 0) {
        return; // a lone column has nowhere to consume into
    }

    // Follow the consumed window: the target column becomes active and the view
    // scrolls the minimum needed to keep it visible. Without this the window
    // could move off-screen while the view stayed behind on its old column.
    const qreal oldViewOffset = viewOffset();
    // Which side the window came from, in strip directions (+1 = left of the
    // target). Captured before the source column can disappear.
    const int sourceSide = target > c ? 1 : -1;

    EmergeTile tile = m_columns[c].tiles.takeAt(ti);
    if (m_columns[c].tiles.isEmpty()) {
        m_columns.removeAt(c);
        if (c < target) {
            target--;
        }
    } else if (m_columns[c].activeTileIdx >= m_columns[c].tiles.size()) {
        m_columns[c].activeTileIdx = m_columns[c].tiles.size() - 1;
    }

    m_columns[target].tiles.append(tile);
    // Track the consumed window in its new column (important for Tabbed).
    m_columns[target].activeTileIdx = m_columns[target].tiles.size() - 1;

    const qreal offset = clampViewOffset(scrollerOffsetFor(target, target - sourceSide, oldViewOffset));
    m_activeColumnIdx = target;
    m_viewAnchor = columnStripPos(target) - offset;
    m_returnTo = {};
    reflow();
}

void EmergeLayoutEngine::expelWindow(Window *window)
{
    const int c = columnOfWindow(window);
    if (c < 0 || m_columns[c].tiles.size() <= 1) {
        return; // already alone in its column
    }
    const int ti = tileIndexOfWindow(window);
    if (ti < 0) {
        return;
    }

    // Follow the expelled window into its new column; otherwise the window
    // lands off-screen while the view stays behind and looks like it vanished.
    const qreal oldViewOffset = viewOffset();

    EmergeTile tile = m_columns[c].tiles.takeAt(ti);
    if (m_columns[c].activeTileIdx >= m_columns[c].tiles.size()) {
        m_columns[c].activeTileIdx = m_columns[c].tiles.size() - 1;
    }

    EmergeColumn column;
    column.id = m_nextColumnId++;
    column.tiles.append(tile);
    column.activeTileIdx = 0;
    // A freshly expelled column gets the policy's default width instead of the
    // struct default (1.0), so it does not dwarf its neighbours.
    column.width.proportion = m_defaultColumnExtent;

    // The new column goes to the right of the old one, or to its left when the
    // old column is already rightmost.
    const bool toTheRight = c != m_columns.size() - 1;
    const int insertAt = toTheRight ? c + 1 : c;
    m_columns.insert(insertAt, column);

    openColumnAt(insertAt, toTheRight ? c : c + 1, oldViewOffset);
    reflow();
}

// ── Queries ─────────────────────────────────────────────────────────────────

QList<Window *> EmergeLayoutEngine::windows() const
{
    QList<Window *> result;
    for (const EmergeColumn &col : m_columns) {
        for (const EmergeTile &tile : col.tiles) {
            if (tile.leaf) {
                result.append(tile.leaf->windows());
            }
        }
    }
    return result;
}

Window *EmergeLayoutEngine::primaryWindow() const
{
    if (m_activeColumnIdx >= 0 && m_activeColumnIdx < m_columns.size()) {
        const EmergeColumn &col = m_columns.at(m_activeColumnIdx);
        if (!col.tiles.isEmpty()) {
            const int ti = qBound(0, col.activeTileIdx, int(col.tiles.size()) - 1);
            if (col.tiles.at(ti).leaf && !col.tiles.at(ti).leaf->windows().isEmpty()) {
                return col.tiles.at(ti).leaf->windows().first();
            }
        }
    }
    for (const EmergeColumn &col : m_columns) {
        for (const EmergeTile &tile : col.tiles) {
            if (tile.leaf && !tile.leaf->windows().isEmpty()) {
                return tile.leaf->windows().first();
            }
        }
    }
    return nullptr;
}

Window *EmergeLayoutEngine::windowInDirection(Window *from, FocusDirection direction) const
{
    const QList<Window *> ws = windows();
    if (ws.isEmpty()) {
        return nullptr;
    }
    if (!from || !ws.contains(from)) {
        return ws.first();
    }

    const int c = columnOfWindow(from);
    const int ti = tileIndexOfWindow(from);
    if (c < 0 || ti < 0) {
        return nullptr;
    }

    // Map the screen direction onto the strip's roles: for a horizontal strip
    // Left/Right walk columns and Up/Down walk the stack; a vertical strip
    // inverts that.
    int dCol = 0;
    int dTile = 0;
    switch (direction) {
    case FocusDirection::Left:
        (m_axis == Qt::Horizontal ? dCol : dTile) = -1;
        break;
    case FocusDirection::Right:
        (m_axis == Qt::Horizontal ? dCol : dTile) = 1;
        break;
    case FocusDirection::Up:
        (m_axis == Qt::Horizontal ? dTile : dCol) = -1;
        break;
    case FocusDirection::Down:
        (m_axis == Qt::Horizontal ? dTile : dCol) = 1;
        break;
    }

    if (dCol != 0) {
        const int nc = qBound(0, c + dCol, int(m_columns.size()) - 1);
        if (nc == c) {
            return nullptr;
        }
        const EmergeColumn &col = m_columns.at(nc);
        if (col.tiles.isEmpty()) {
            return nullptr;
        }
        const int nt = qBound(0, qMin(ti, int(col.tiles.size()) - 1), int(col.tiles.size()) - 1);
        if (col.tiles.at(nt).leaf && !col.tiles.at(nt).leaf->windows().isEmpty()) {
            return col.tiles.at(nt).leaf->windows().first();
        }
        return nullptr;
    }

    const EmergeColumn &col = m_columns.at(c);
    const int nt = qBound(0, ti + dTile, int(col.tiles.size()) - 1);
    if (nt == ti) {
        return nullptr;
    }
    int flat = 0;
    for (int cc = 0; cc < c; ++cc) {
        flat += m_columns.at(cc).tiles.size();
    }
    flat += nt;
    return ws.value(flat);
}

// ── Viewport / focus verbs ──────────────────────────────────────────────────

void EmergeLayoutEngine::setViewportOffset(qreal offset)
{
    if (m_activeColumnIdx < 0 || m_activeColumnIdx >= m_columns.size()) {
        return;
    }
    m_viewAnchor = columnStripPos(m_activeColumnIdx) - offset;
    reflow();
}

qreal EmergeLayoutEngine::viewportOffset() const
{
    return viewOffset();
}

EmergeViewportSnapshot EmergeLayoutEngine::viewportSnapshot() const
{
    EmergeViewportSnapshot snap;
    if (m_activeColumnIdx < 0 || m_activeColumnIdx >= m_columns.size()) {
        return snap;
    }

    snap.valid = true;
    snap.activeIndex = m_activeColumnIdx;
    snap.viewOffset = viewOffset();
    const qreal viewEnd = snap.viewOffset + 1.0;
    constexpr qreal epsilon = 1e-6;

    qreal cursor = 0.0;
    for (int i = 0; i < m_columns.size(); ++i) {
        const qreal extent = resolveColumnExtentRel(m_columns.at(i));
        if (extent <= 0.0) {
            continue;
        }
        if (cursor + extent <= snap.viewOffset + epsilon) {
            // Fully before the viewport (left/up). Strip order means the first
            // entry is the farthest from the viewport.
            snap.columnsLeft.append(i);
        } else if (cursor >= viewEnd - epsilon) {
            // Fully past the viewport (right/down). Strip order means the first
            // entry is the nearest to the viewport.
            snap.columnsRight.append(i);
        }
        cursor += extent;
    }
    return snap;
}

void EmergeLayoutEngine::focusAdjacentColumn(int delta)
{
    if (m_columns.isEmpty()) {
        return;
    }
    const int current = m_activeColumnIdx >= 0 ? m_activeColumnIdx : 0;
    const int next = qBound(0, current + delta, int(m_columns.size()) - 1);
    if (next == current && m_activeColumnIdx >= 0) {
        return;
    }
    setActiveColumn(next);
    reflow();
}

void EmergeLayoutEngine::focusColumnLeft()
{
    focusAdjacentColumn(-1);
}

void EmergeLayoutEngine::focusColumnRight()
{
    focusAdjacentColumn(1);
}

void EmergeLayoutEngine::focusColumn(int index)
{
    if (index < 0 || index >= m_columns.size()) {
        return;
    }
    if (index != m_activeColumnIdx) {
        setActiveColumn(index);
    }
    reflow();

    // Hand keyboard focus to the column so the scroll matches what the user
    // clicked; the controller's windowActivated hook then re-anchors the view.
    if (Window *target = primaryWindow()) {
        workspace()->activateWindow(target);
    }
}

void EmergeLayoutEngine::moveColumnLeft()
{
    moveWindow(primaryWindow(), -1);
}

void EmergeLayoutEngine::moveColumnRight()
{
    moveWindow(primaryWindow(), 1);
}

void EmergeLayoutEngine::switchPresetColumnWidth()
{
    if (m_activeColumnIdx < 0 || m_activeColumnIdx >= m_columns.size()) {
        return;
    }
    if (m_columns.at(m_activeColumnIdx).width.fullWidth) {
        return; // a 100% app-rule column is locked
    }
    const qreal current = resolveColumnExtentRel(m_columns.at(m_activeColumnIdx));
    const int idx = cyclePresetIndexByExtent(m_presetColumnWidths, current, 1);
    if (idx < 0) {
        return;
    }
    // Change only this column's width, then scroll the view to keep it visible.
    // Neighbours keep their widths and are pushed aside / off-screen.
    const qreal oldViewOffset = viewOffset();
    const bool wasPinned = m_columns.at(m_activeColumnIdx).width.pinned;
    m_columns[m_activeColumnIdx].width = EmergeColumnWidth{};
    m_columns[m_activeColumnIdx].width.proportion = clampColumnExtent(m_activeColumnIdx, m_presetColumnWidths.at(idx));
    m_columns[m_activeColumnIdx].width.pinned = wasPinned;
    // Under Emerge a lone unpinned column always fills the viewport, so cycling
    // it is a visual no-op; flagging it would wrongly keep it full once a second
    // column opens. A pinned (app-rule) column keeps a real width, as does any
    // Kweri column, so those are flagged.
    if (wasPinned || m_columns.size() > 1 || isKweriPolicy()) {
        m_columns[m_activeColumnIdx].width.userSet = true;
    }
    updateViewForWidthChange(m_activeColumnIdx, oldViewOffset);
    reflow();
}

void EmergeLayoutEngine::adjustColumnRatio(qreal delta)
{
    if (m_activeColumnIdx < 0 || m_activeColumnIdx >= m_columns.size() || qFuzzyIsNull(delta)) {
        return;
    }
    if (m_columns.at(m_activeColumnIdx).width.fullWidth) {
        return; // a 100% app-rule column is locked
    }
    const qreal current = resolveColumnExtentRel(m_columns.at(m_activeColumnIdx));
    const qreal oldViewOffset = viewOffset();
    const bool wasPinned = m_columns.at(m_activeColumnIdx).width.pinned;
    m_columns[m_activeColumnIdx].width = EmergeColumnWidth{};
    m_columns[m_activeColumnIdx].width.proportion = clampColumnExtent(m_activeColumnIdx, current + delta);
    m_columns[m_activeColumnIdx].width.pinned = wasPinned;
    if (wasPinned || m_columns.size() > 1 || isKweriPolicy()) {
        m_columns[m_activeColumnIdx].width.userSet = true;
    }
    updateViewForWidthChange(m_activeColumnIdx, oldViewOffset);
    reflow();
}

void EmergeLayoutEngine::adjustTileSize(Window *window, qreal weightDelta, Qt::Orientation axis)
{
    if (qFuzzyIsNull(weightDelta)) {
        return;
    }
    const int c = columnOfWindow(window);
    const int ti = tileIndexOfWindow(window);
    if (c < 0 || ti < 0) {
        return;
    }

    const bool crossAxis = (m_axis == Qt::Horizontal) ? (axis == Qt::Vertical) : (axis == Qt::Horizontal);
    if (!crossAxis) {
        // Main axis: the drag changes this column's width. The view scrolls to
        // keep it visible; neighbouring columns are not resized.
        if (m_columns.at(c).width.fullWidth) {
            return; // a 100% app-rule column is locked
        }
        const qreal current = resolveColumnExtentRel(m_columns.at(c));
        const qreal oldViewOffset = viewOffset();
        const bool wasPinned = m_columns.at(c).width.pinned;
        m_columns[c].width = EmergeColumnWidth{};
        m_columns[c].width.proportion = clampColumnExtent(c, current + weightDelta);
        m_columns[c].width.pinned = wasPinned;
        if (wasPinned || m_columns.size() > 1 || isKweriPolicy()) {
            m_columns[c].width.userSet = true;
        }
        updateViewForWidthChange(c, oldViewOffset);
        reflow();
        return;
    }

    EmergeColumn &col = m_columns[c];
    const int n = col.tiles.size();
    if (n < 2) {
        return;
    }
    const int neighbour = (ti < n - 1) ? ti + 1 : ti - 1;
    if (neighbour < 0 || neighbour >= n) {
        return;
    }

    EmergeWindowHeight &self = col.tiles[ti].height;
    EmergeWindowHeight &other = col.tiles[neighbour].height;
    const qreal selfWeight = (self.kind == EmergeHeightKind::Auto) ? self.weight : DefaultWeight;
    const qreal otherWeight = (other.kind == EmergeHeightKind::Auto) ? other.weight : DefaultWeight;

    const qreal newSelf = std::clamp(selfWeight + weightDelta, MinWeight, MaxWeight);
    const qreal actualDelta = newSelf - selfWeight;
    const qreal newOther = std::clamp(otherWeight - actualDelta, MinWeight, MaxWeight);
    if (qFuzzyCompare(newSelf, selfWeight) && qFuzzyCompare(newOther, otherWeight)) {
        return;
    }

    // A resize settles a concrete height, so an explicit resize drops any
    // Fixed/Preset intent in favour of the new Auto weight.
    self.kind = EmergeHeightKind::Auto;
    self.weight = newSelf;
    other.kind = EmergeHeightKind::Auto;
    other.weight = newOther;
    reflow();
}

void EmergeLayoutEngine::interactiveResizeEnded(Window *window, const RectF &before, const RectF &after,
                                                Qt::Edge edge, const QSizeF &outputSize)
{
    if (!window || before.size() == QSizeF() || after.size() == QSizeF() || outputSize.width() <= 0.0
        || outputSize.height() <= 0.0) {
        return;
    }
    const int c = columnOfWindow(window);
    if (c < 0) {
        return;
    }

    const bool horizontal = m_axis == Qt::Horizontal;
    const bool mainAxisEdge = horizontal ? (edge == Qt::LeftEdge || edge == Qt::RightEdge)
                                         : (edge == Qt::TopEdge || edge == Qt::BottomEdge);
    if (!mainAxisEdge) {
        // Cross axis: the per-tile height stack handles it.
        LayoutEngine::interactiveResizeEnded(window, before, after, edge, outputSize);
        return;
    }

    // A locked full-width column has no divider to drag; this also covers the
    // lone-column branch below.
    if (m_columns.at(c).width.fullWidth) {
        return;
    }

    // Main axis: the drag moves the divider between this column and its
    // neighbour on the dragged side. Trading the width between just those two
    // keeps the strip's total extent constant, so a drag never reveals an
    // off-screen column (which would show three at once) and never leaves empty
    // space.
    qreal delta = 0.0;
    if (horizontal) {
        delta = (edge == Qt::RightEdge) ? (after.right() - before.right()) / outputSize.width()
                                        : (before.left() - after.left()) / outputSize.width();
    } else {
        delta = (edge == Qt::BottomEdge) ? (after.bottom() - before.bottom()) / outputSize.height()
                                         : (before.top() - after.top()) / outputSize.height();
    }
    if (qFuzzyIsNull(delta)) {
        return;
    }

    const bool leadingDrag = horizontal ? (edge == Qt::LeftEdge) : (edge == Qt::TopEdge);
    int neighbour = leadingDrag ? (c - 1) : (c + 1);
    if (neighbour < 0 || neighbour >= m_columns.size()) {
        neighbour = leadingDrag ? (c + 1) : (c - 1);
    }
    if (neighbour < 0 || neighbour >= m_columns.size()) {
        // Under Emerge a lone unpinned column simply fills the viewport, so its
        // edge drag is a no-op. A pinned (app-rule) column, and every Kweri
        // column, can still be dragged and takes manual ownership of its width.
        if (!m_columns.at(c).width.pinned && !isKweriPolicy()) {
            reflow();
            return;
        }
        const qreal loneOld = resolveColumnExtentRel(m_columns.at(c));
        const qreal loneViewOffset = viewOffset();
        const bool lonePinned = m_columns.at(c).width.pinned;
        m_columns[c].width = EmergeColumnWidth{};
        m_columns[c].width.proportion = clampColumnExtent(c, loneOld + delta);
        m_columns[c].width.userSet = true;
        m_columns[c].width.pinned = lonePinned;
        updateViewForWidthChange(c, loneViewOffset);
        reflow();
        return;
    }

    if (m_columns.at(neighbour).width.fullWidth) {
        return; // never drag a normal column into a locked full-width one
    }

    const bool selfPinned = m_columns.at(c).width.pinned;
    const bool neighbourPinned = m_columns.at(neighbour).width.pinned;
    const qreal selfOld = resolveColumnExtentRel(m_columns.at(c));
    const qreal neighbourOld = resolveColumnExtentRel(m_columns.at(neighbour));
    const qreal selfTarget = clampColumnExtent(c, selfOld + delta);
    // The neighbour absorbs the opposite change, clamped so it stays valid; the
    // self width is re-derived from the clamped neighbour so the pair's total is
    // preserved exactly.
    qreal neighbourTarget = qBound(MinColumnExtent, neighbourOld - (selfTarget - selfOld), qreal(1.0));
    if (isKweriPolicy()) {
        neighbourTarget = clampColumnExtent(neighbour, neighbourTarget);
    }
    const qreal actual = neighbourOld - neighbourTarget;

    const qreal oldViewOffset = viewOffset();
    m_columns[c].width = EmergeColumnWidth{};
    m_columns[c].width.proportion = selfOld + actual;
    m_columns[c].width.userSet = true;
    m_columns[c].width.pinned = selfPinned;
    m_columns[neighbour].width = EmergeColumnWidth{};
    m_columns[neighbour].width.proportion = neighbourTarget;
    m_columns[neighbour].width.userSet = true;
    m_columns[neighbour].width.pinned = neighbourPinned;
    updateViewForWidthChange(c, oldViewOffset);
    reflow();
}

// ── Relayout ────────────────────────────────────────────────────────────────

void EmergeLayoutEngine::reflow()
{
    if (!m_root) {
        return;
    }
    m_axis = effectiveAxis();
    if (m_columns.isEmpty()) {
        // Still announce: the D-Bus bridge publishes an empty viewport when the
        // last column of the active strip goes away.
        Q_EMIT layoutChanged();
        return;
    }

    // Keep the strip at least one viewport wide so the screen is never empty.
    normalizeWidthsToFill();

    // Clamp the view to the strip so the viewport is always filled: an
    // out-of-range offset (e.g. after a resize or a focus change) would show
    // empty space past the end of the strip. Write the corrected anchor back so
    // repeated reflows cannot accumulate drift.
    const qreal rawView = viewOffset();
    const qreal view = clampViewOffset(rawView);
    if (m_activeColumnIdx >= 0 && m_activeColumnIdx < m_columns.size() && qAbs(view - rawView) > 1e-6) {
        m_viewAnchor = columnStripPos(m_activeColumnIdx) - view;
    }

    // Resolve every column's main-axis placement once, so the off-view columns
    // are known before anything moves and the peek band can be sized first.
    struct PlacedColumn
    {
        int index;
        qreal mainPos;
        qreal extent;
        bool offView;
        bool peek = false;
    };
    QList<PlacedColumn> placed;
    QList<int> offViewColumns;
    qreal cursor = -view;
    for (int ci = 0; ci < m_columns.size(); ++ci) {
        const EmergeColumn &col = m_columns.at(ci);
        const qreal extent = resolveColumnExtentRel(col);
        if (extent <= 0.0 || col.tiles.isEmpty()) {
            continue;
        }
        const bool offView = (cursor + extent <= 0.0) || (cursor >= 1.0);
        placed.append({ci, cursor, extent, offView});
        if (offView) {
            offViewColumns.append(int(placed.size()) - 1);
        }
        cursor += extent;
    }

    // While a locked full-width column is off-view, a lone visible normal
    // column expands to the tiled width. Its stored width is untouched, so a
    // second normal column immediately restores the normal split.
    bool hasHiddenFullWidth = false;
    int visibleNormalCount = 0;
    int loneVisibleNormal = -1;
    for (const PlacedColumn &pc : placed) {
        if (m_columns.at(pc.index).width.fullWidth) {
            if (pc.offView) {
                hasHiddenFullWidth = true;
            }
            continue;
        }
        if (!pc.offView) {
            ++visibleNormalCount;
            loneVisibleNormal = pc.index;
        }
    }
    const bool fillLoneNormal = hasHiddenFullWidth && visibleNormalCount == 1;

    // A locked full-width column never enters the tiled area as a sliver, so the
    // bottom peek band excludes it (side peek in the outer gap is still fine).
    QList<int> peekCandidates;
    for (int i : std::as_const(offViewColumns)) {
        if (!m_columns.at(placed.at(i).index).width.fullWidth) {
            peekCandidates.append(i);
        }
    }

    // The bottom peek band only exists when it can be seen: enabled, sideways
    // parking off (it takes precedence), at least one non-full-width column
    // fully off-view, and no monitor underneath to bleed onto.
    qreal peekFrac = 0.0;
    const qreal crossPx = outputCrossPx();
    if (!m_parkSideways && m_peekEnabled && !peekCandidates.isEmpty() && m_peekHeightPx > 0 && crossPx > 0.0
        && !outputHasMonitorBelow()) {
        peekFrac = qBound(qreal(0.0), m_peekHeightPx / crossPx, qreal(0.4));
    }

    // Only the nearest MaxPeekedColumns off-view columns peek; the rest stay
    // parked. Slots are then divided evenly rather than by column width, so a
    // wide column and a narrow one peek at the same size.
    int peeked = 0;
    if (peekFrac > 0.0) {
        const auto distanceFromViewport = [&placed](int i) {
            const PlacedColumn &pc = placed.at(i);
            return (pc.mainPos + pc.extent <= 0.0) ? -(pc.mainPos + pc.extent) : (pc.mainPos - 1.0);
        };
        if (peekCandidates.size() > MaxPeekedColumns) {
            std::sort(peekCandidates.begin(), peekCandidates.end(), [&distanceFromViewport](int a, int b) {
                return distanceFromViewport(a) < distanceFromViewport(b);
            });
            peekCandidates = peekCandidates.mid(0, MaxPeekedColumns);
        }
        for (int i : std::as_const(peekCandidates)) {
            placed[i].peek = true;
        }
        peeked = int(peekCandidates.size());
    }
    const qreal crossScale = 1.0 - peekFrac;

    // Side parking: fully off-view columns line up just beyond the viewport
    // edge, nearest to the viewport first. A column whose swept parking region
    // touches another output is left out of the map and falls back to the
    // below-union park.
    QHash<int, qreal> sideParkPositions;
    if (m_parkSideways) {
        const qreal mainPx = outputMainPx();
        if (mainPx > 0.0) {
            QList<int> leftOff;
            QList<int> rightOff;
            for (int i = 0; i < placed.size(); ++i) {
                const PlacedColumn &pc = placed.at(i);
                if (!pc.offView || pc.peek) {
                    continue;
                }
                if (pc.mainPos + pc.extent <= 0.0) {
                    leftOff.append(i);
                } else {
                    rightOff.append(i);
                }
            }

            const qreal sideMargin = ParkMargin / mainPx;
            const qreal gap = mainGapRel();
            const qreal gapPx = m_root ? m_root->gapBetween() : 0.0;
            const QMarginsF margins = m_root ? m_root->gapMargins() : QMarginsF();
            const bool horizontal = effectiveAxis() == Qt::Horizontal;
            const Qt::Edge leadingEdge = horizontal ? Qt::LeftEdge : Qt::TopEdge;
            const Qt::Edge trailingEdge = horizontal ? Qt::RightEdge : Qt::BottomEdge;
            // Side peek must leave the full GapBetween between the parked window
            // and the tiled one: windowGeometry() subtracts half the gap from the
            // peek's visible edge, so the cursor is pulled in by the other half.
            // The visible sliver is therefore outerGap - GapBetween; a gap
            // smaller than GapBetween yields a negative peek (fully hidden).
            qreal leadingPeek = 0.0;
            qreal trailingPeek = 0.0;
            if (m_sidePeek) {
                const qreal leadingGap = horizontal ? margins.left() : margins.top();
                const qreal trailingGap = horizontal ? margins.right() : margins.bottom();
                leadingPeek = (leadingGap - gapPx / 2.0) / mainPx;
                trailingPeek = (trailingGap - gapPx / 2.0) / mainPx;
            }

            qreal leftCursor = m_sidePeek ? leadingPeek : -sideMargin;
            for (int i = int(leftOff.size()) - 1; i >= 0; --i) {
                const PlacedColumn &pc = placed.at(leftOff.at(i));
                const qreal parkMainPos = leftCursor - pc.extent;
                if (sideParkIsClear(leadingEdge, parkMainPos, pc.extent)) {
                    sideParkPositions.insert(pc.index, parkMainPos);
                }
                leftCursor = parkMainPos - gap;
            }

            qreal rightCursor = m_sidePeek ? 1.0 - trailingPeek : 1.0 + sideMargin;
            for (int at : std::as_const(rightOff)) {
                const PlacedColumn &pc = placed.at(at);
                const qreal parkMainPos = rightCursor;
                if (sideParkIsClear(trailingEdge, parkMainPos, pc.extent)) {
                    sideParkPositions.insert(pc.index, parkMainPos);
                }
                rightCursor = parkMainPos + pc.extent + gap;
            }
        }
    }

    // Where parked tiles land, computed once per pass.
    const int unionBottom = unionBottomPx();
    qreal peekCursor = 0.0;

    for (const PlacedColumn &pc : placed) {
        EmergeColumn &col = m_columns[pc.index];

        if (pc.offView) {
            if (pc.peek && peeked > 0) {
                // Peeked columns share the band evenly, in strip order, so a
                // column on the left stays left and one on the right stays
                // right; windowGeometry's half-gaps separate the slots.
                const qreal slot = 1.0 / qreal(peeked);
                peekColumn(pc.index, peekCursor, slot, peekFrac, unionBottom);
                peekCursor += slot;
            } else if (const auto parkIt = sideParkPositions.constFind(pc.index);
                       parkIt != sideParkPositions.cend()) {
                parkColumnSideways(pc.index, parkIt.value(), pc.extent, crossScale);
            } else {
                for (const EmergeTile &tile : col.tiles) {
                    parkTile(tile.leaf, pc.extent, 1.0, unionBottom);
                }
            }
            continue;
        }

        // A lone visible normal column while a locked column is hidden fills
        // the tiled width; its stored width and placement stay unchanged.
        const bool fillThisColumn = fillLoneNormal && pc.index == loneVisibleNormal;
        const qreal renderPos = fillThisColumn ? 0.0 : pc.mainPos;
        const qreal renderExtent = fillThisColumn ? 1.0 : pc.extent;

        if (col.display == EmergeColumnDisplay::Tabbed) {
            // Only the active tile occupies the column; the rest are parked so
            // they render nowhere.
            const int active = qBound(0, col.activeTileIdx, int(col.tiles.size()) - 1);
            for (int ti = 0; ti < col.tiles.size(); ++ti) {
                CustomTile *leaf = col.tiles.at(ti).leaf;
                if (!leaf) {
                    continue;
                }
                if (ti == active) {
                    setTileRect(leaf, renderPos, 0.0, renderExtent, crossScale, unionBottom);
                } else {
                    parkTile(leaf, pc.extent, crossScale, unionBottom);
                }
            }
        } else {
            QList<qreal> heights;
            resolveCrossExtents(col, heights);
            qreal cross = 0.0;
            for (int ti = 0; ti < col.tiles.size(); ++ti) {
                CustomTile *leaf = col.tiles.at(ti).leaf;
                const qreal height = heights.value(ti, 1.0) * crossScale;
                setTileRect(leaf, renderPos, cross, renderExtent, height, unionBottom);
                cross += height;
            }
        }
    }

    Q_EMIT layoutChanged();
}

// ── Config ──────────────────────────────────────────────────────────────────

void EmergeLayoutEngine::setEmergePresetColumnWidths(const QList<qreal> &presets)
{
    if (presets.isEmpty()) {
        return;
    }
    m_presetColumnWidths = presets;
    reflow();
}

void EmergeLayoutEngine::setEmergePresetWindowHeights(const QList<qreal> &presets)
{
    if (presets.isEmpty()) {
        return;
    }
    m_presetWindowHeights = presets;
    reflow();
}

void EmergeLayoutEngine::setEmergeWindowWidthRules(const QHash<QString, qreal> &rules)
{
    m_appWidthRules = rules;

    bool changed = false;
    for (EmergeColumn &col : m_columns) {
        CustomTile *leaf = col.tiles.isEmpty() ? nullptr : col.tiles.first().leaf;
        const QList<Window *> windows = leaf ? leaf->windows() : QList<Window *>();
        const std::optional<qreal> fraction = windows.isEmpty() ? std::nullopt : appWidthFraction(windows.first());

        if (fraction && *fraction >= 1.0 - 1e-6) {
            // A 100% rule locks the column: it overrides even a manual width, so
            // already-open windows pick it up on the next config push.
            if (!col.width.fullWidth) {
                col.width = EmergeColumnWidth{};
                col.width.kind = EmergeWidthKind::Proportion;
                col.width.proportion = 1.0;
                col.width.fullWidth = true;
                col.width.userSet = true;
                col.width.pinned = true;
                col.width.ruleOwned = true;
                changed = true;
            }
            continue;
        }

        if (fraction) {
            // Sub-100% rule. If a rule (or the full-width lock) owns the column,
            // update it in place, clearing the full-width lock; otherwise keep
            // the historical "only adopt an untouched column" behaviour.
            if (col.width.ruleOwned || col.width.fullWidth) {
                const bool wasFull = col.width.fullWidth;
                if (wasFull || col.width.kind != EmergeWidthKind::Proportion
                    || !qFuzzyCompare(col.width.proportion, *fraction)) {
                    col.width.kind = EmergeWidthKind::Proportion;
                    col.width.proportion = *fraction;
                    col.width.fullWidth = false;
                    col.width.ruleOwned = true;
                    changed = true;
                }
            } else if (!col.width.userSet) {
                col.width.kind = EmergeWidthKind::Proportion;
                col.width.proportion = *fraction;
                col.width.fullWidth = false;
                col.width.userSet = true;
                col.width.pinned = true;
                col.width.ruleOwned = true;
                changed = true;
            }
            continue;
        }

        if (col.width.ruleOwned || col.width.fullWidth) {
            col.width = EmergeColumnWidth{};
            col.width.proportion = (m_columns.size() == 1 && !isKweriPolicy()) ? 1.0 : m_defaultColumnExtent;
            changed = true;
        }
    }

    if (changed) {
        reflow();
    }
}

void EmergeLayoutEngine::refreshWindowWidthRule(Window *window)
{
    const int c = columnOfWindow(window);
    if (c < 0) {
        return;
    }
    EmergeColumn &col = m_columns[c];
    if (col.tiles.size() != 1) {
        return;
    }
    const std::optional<qreal> fraction = appWidthFraction(window);
    if (!fraction) {
        return;
    }
    const bool fullWidth = *fraction >= 1.0 - 1e-6;
    if (!fullWidth && (col.width.userSet || col.width.pinned)) {
        // A sub-100% late rule keeps the historical early-out; only the 100%
        // lock overrides an existing manual width.
        return;
    }
    if (fullWidth && col.width.fullWidth) {
        return;
    }
    col.width.kind = EmergeWidthKind::Proportion;
    col.width.proportion = fullWidth ? 1.0 : *fraction;
    col.width.fullWidth = fullWidth;
    col.width.userSet = true;
    col.width.pinned = true;
    col.width.ruleOwned = true;
    reflow();
}

void EmergeLayoutEngine::setEmergeAxis(int axis)
{
    m_axisSetting = qBound(0, axis, 2);
    reflow();
}

void EmergeLayoutEngine::setEmergeColumnPolicy(int policy)
{
    const ColumnPolicy clamped = static_cast<ColumnPolicy>(qBound(0, policy, 1));
    if (m_columnPolicy == clamped) {
        return;
    }
    m_columnPolicy = clamped;
    if (clamped == ColumnPolicy::Kweri) {
        // Kweri does not rebalance, so re-default the columns nobody has
        // touched; user-set and app-rule widths keep their explicit value.
        for (EmergeColumn &col : m_columns) {
            if (col.width.userSet || col.width.pinned) {
                continue;
            }
            col.width.kind = EmergeWidthKind::Proportion;
            col.width.proportion = m_defaultColumnExtent;
        }
    } else {
        // Emerge re-derives the balanced widths and normalises the strip.
        rebalanceColumnWidths();
    }
    reflow();
}

void EmergeLayoutEngine::setEmergeScrollMode(int mode)
{
    const ScrollMode clamped = static_cast<ScrollMode>(qBound(0, mode, 3));
    if (m_scrollMode == clamped) {
        return;
    }
    m_scrollMode = clamped;
    reflow();
}

void EmergeLayoutEngine::setEmergeDefaultColumnWidth(qreal fraction)
{
    const qreal clamped = qBound(MinColumnExtent, fraction, qreal(1.0));
    if (qFuzzyCompare(m_defaultColumnExtent, clamped)) {
        return;
    }
    m_defaultColumnExtent = clamped;
    reflow();
}

void EmergeLayoutEngine::setEmergeMaximizeSingleColumn(bool enabled)
{
    if (m_maximizeSingleColumn == enabled) {
        return;
    }
    m_maximizeSingleColumn = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergeCenterGridWhenFits(bool enabled)
{
    if (m_centerGridWhenFits == enabled) {
        return;
    }
    m_centerGridWhenFits = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergeAlwaysCenterSingleColumn(bool enabled)
{
    if (m_alwaysCenterSingleColumn == enabled) {
        return;
    }
    m_alwaysCenterSingleColumn = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergeTabbedByDefault(bool enabled)
{
    if (m_tabbedByDefault == enabled) {
        return;
    }
    m_tabbedByDefault = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergeKeepWindowSize(bool enabled)
{
    if (m_keepWindowSize == enabled) {
        return;
    }
    m_keepWindowSize = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergePeek(bool enabled)
{
    if (m_peekEnabled == enabled) {
        return;
    }
    m_peekEnabled = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergePeekHeightPx(int heightPx)
{
    const int clamped = qBound(0, heightPx, 1000);
    if (m_peekHeightPx == clamped) {
        return;
    }
    m_peekHeightPx = clamped;
    reflow();
}

void EmergeLayoutEngine::setEmergeParkSideways(bool enabled)
{
    if (m_parkSideways == enabled) {
        return;
    }
    m_parkSideways = enabled;
    reflow();
}

void EmergeLayoutEngine::setEmergeSidePeek(bool enabled)
{
    if (m_sidePeek == enabled) {
        return;
    }
    m_sidePeek = enabled;
    reflow();
}

} // namespace KWin
