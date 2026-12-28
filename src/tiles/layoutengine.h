/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KWin Tiling Fork
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/rect.h"
#include "kwin_export.h"

#include <QList>
#include <QObject>

namespace KWin
{

class RootTile;
class Window;

/**
 * Abstract interface for tiling layout algorithms.
 *
 * A LayoutEngine is attached to a RootTile. It owns the creation and destruction
 * of the leaf tiles under that root, and it decides their geometries. It does not
 * touch Window objects directly; TilingController adds/removes windows to/from the
 * engine, and the engine routes the windows into Tile leaves.
 */
class KWIN_EXPORT LayoutEngine : public QObject
{
    Q_OBJECT

public:
    /**
     * Identifies a layout engine implementation. The integer value is what is
     * stored in kwinrc; append new kinds to the end and never reorder.
     */
    enum class LayoutKind {
        MasterStack = 0,
        Stacked = 1,
        CenterTile = 2,
        Monocle = 3,
        AutoGrid = 4,
        Columns = 5,
        Emerge = 6,
    };

    static QString layoutKindToString(LayoutKind kind);
    static LayoutKind layoutKindFromString(const QString &name, LayoutKind fallback = LayoutKind::MasterStack);

    /**
     * Returns a human-readable display name for the given layout kind,
     * suitable for on-screen notifications and user-facing UI.
     */
    static QString layoutDisplayName(LayoutKind kind);

    explicit LayoutEngine(QObject *parent = nullptr);
    ~LayoutEngine() override;

    /**
     * Returns the kind of layout implemented by this engine.
     */
    virtual LayoutKind layoutKind() const = 0;

    /**
     * Called once when the engine is assigned to a RootTile.
     */
    virtual void attach(RootTile *root) = 0;

    /**
     * Window lifecycle hooks.
     */
    virtual void addWindow(Window *window) = 0;
    virtual void removeWindow(Window *window) = 0;

    /**
     * Move a window by a delta in the layout order.
     * Positive delta moves forward in the order.
     */
    virtual void moveWindow(Window *window, int delta) = 0;

    /**
     * Called when an interactive move of a tiled window starts.
     * The engine should remember the window's source position so it can be
     * restored or swapped on release.
     */
    virtual void beginMoveWindow(Window *window) { Q_UNUSED(window) }

    /**
     * Called when an interactive move of a tiled window ends.
     * If @p target is non-null, the dragged @p window should take the target's
     * place and the target should take the window's original place.
     * If @p target is null, the window should be restored to its original place.
     * Returns true if the engine handled the window.
     */
    virtual bool endMoveWindow(Window *window, Window *target) { Q_UNUSED(window) Q_UNUSED(target) return false; }

    /**
     * Where on the target window an interactive drag was released.
     *
     * Swap        — the cursor was over the middle of the target; the dragged
     *               window and the target trade places (classic behaviour).
     * InsertLeft  — the cursor was over the left zone of the target.
     * InsertRight — the cursor was over the right zone of the target.
     * InsertAbove — the cursor was over the top zone of the target.
     * InsertBelow — the cursor was over the bottom zone of the target.
     *
     * The four insert zones are interpreted by each layout in its own terms:
     * order-based layouts read Left/Above as "before the target" and
     * Right/Below as "after"; column-based layouts add a new adjacent column
     * for Left/Right and stack into the target's column for Above/Below.
     */
    enum class DropZone {
        Swap,
        InsertLeft,
        InsertRight,
        InsertAbove,
        InsertBelow,
    };

    /**
     * Drop-zone aware variant of endMoveWindow(). Called when an interactive
     * move ends and the controller knows which zone of the target window the
     * cursor was released over. Tries insertWindow() first, then falls back to
     * endMoveWindow() so engines that do not distinguish zones keep working.
     * Returns true if the engine handled the window.
     */
    virtual bool endMoveWindowOnZone(Window *window, Window *target, DropZone zone)
    {
        if (insertWindow(window, target, zone)) {
            return true;
        }
        return endMoveWindow(window, target);
    }

    /**
     * Drop-zone aware insertion of a window that is already part of this
     * engine — or was, and is currently detached by an interactive drag.
     *
     * Moves @p window so it sits adjacent to @p target in the requested
     * direction, with the other windows shifting accordingly. Unlike
     * endMoveWindow() this does not depend on beginMoveWindow() bookkeeping,
     * so it also works for a window that was just adopted from another
     * output/desktop.
     *
     * Returns true if the engine handled the window.
     */
    virtual bool insertWindow(Window *window, Window *target, DropZone zone)
    {
        Q_UNUSED(window) Q_UNUSED(target) Q_UNUSED(zone)
        return false;
    }

    /**
     * Column-consume action (Columns layout).
     *
     * Moves @p window out of its column and into the column to its right; if
     * there is no column to the right, it joins the column to its left.
     * No-op for layouts without a column concept.
     */
    virtual void consumeWindow(Window *window) { Q_UNUSED(window) }

    /**
     * Column-expel action (Columns layout).
     *
     * Removes @p window from its column and gives it its own new column,
     * inserted to the right of its old column (or to the left if its old
     * column is the rightmost). No-op for layouts without a column concept.
     */
    virtual void expelWindow(Window *window) { Q_UNUSED(window) }

    /**
     * Sets the maximum number of columns the layout may grow to. Only
     * meaningful for column-based layouts; ignored by everything else.
     */
    virtual void setMaxColumns(int maxColumns) { Q_UNUSED(maxColumns) }

    /**
     * Called when a dragged tiled window was moved to a different output and
     * should be removed from this engine's layout. The engine should clean up
     * the empty source tile and reflow the remaining windows.
     */
    virtual void cancelMoveWindow(Window *window) { Q_UNUSED(window) }

    /**
     * Remove any leaves whose window list is empty (e.g. a window that was
     * detached by an outside path such as Window::exitQuickTileMode(), which
     * maximized windows go through). The orphaned empty leaf is destroyed and
     * the remaining leaves reflow to fill the gap. No-op when there are no
     * empty leaves.
     */
    virtual void pruneEmptyLeaves() { }

    /**
     * Recompute all tile geometries. Called after config changes, output resize,
     * or when the engine's internal order changes.
     */
    virtual void reflow() = 0;

    /**
     * Returns all tiled windows managed by this engine in layout order.
     */
    virtual QList<Window *> windows() const = 0;

    /**
     * Returns the first window in the layout (e.g. the master window).
     */
    virtual Window *primaryWindow() const = 0;

    /**
     * Emerge-layout support. Bounded layouts return false and ignore viewport.
     */
    virtual bool supportsViewport() const { return false; }
    virtual void setViewportOffset(qreal offset) { Q_UNUSED(offset) }
    virtual qreal viewportOffset() const { return 0.0; }

    /**
     * Emerge-specific column actions. No-op for bounded layouts.
     */
    virtual void focusColumnLeft() {}
    virtual void focusColumnRight() {}
    virtual void moveColumnLeft() {}
    virtual void moveColumnRight() {}
    virtual void switchPresetColumnWidth() {}
    /**
     * Emerge: scroll the strip so the active column is centred, within the
     * scroll mode's limits. No-op for bounded layouts.
     */
    virtual void centerColumn() {}

    /**
     * Per-tile resize support. Bounded layouts return false and ignore
     * adjustTileSize / adjustColumnRatio.
     *
     * @p weightDelta is in weight units (additive). The engine clamps the new
     * weight to a sane range internally and reflows the affected column.
     * @p axis is the direction of the resize. For a master/stack layout, the
     * horizontal axis moves the column divider; the vertical axis moves the
     * active leaf's share within its column. For a single-column stacked
     * layout, only the vertical axis is meaningful.
     */
    virtual bool supportsPerTileResize() const { return false; }
    virtual void adjustTileSize(Window *window, qreal weightDelta, Qt::Orientation axis)
    {
        Q_UNUSED(window)
        Q_UNUSED(weightDelta)
        Q_UNUSED(axis)
    }
    virtual void adjustColumnRatio(qreal delta) { Q_UNUSED(delta) }

    /**
     * Edge-aware interactive resize callback.
     *
     * Called from TilingController::endInteractiveResize when the user releases
     * a mouse-driven resize of a tiled window. The engine receives the full
     * context — the window that was grabbed, the geometry before/after the drag,
     * the edge that was grabbed, and the output size in pixels — so it can
     * decide the correct adjustments to its internal weights/ratios.
     *
     * The default implementation converts the delta to the pre-computed weight
     * delta and axis (matching the behaviour of the old code path) and forwards
     * to adjustTileSize(). Override in each engine to implement push/pull
     * vertical resizes, correct horizontal delta sign for non-master columns,
     * and screen-edge no-ops.
     */
    virtual void interactiveResizeEnded(Window *window, const RectF &before, const RectF &after,
                                        Qt::Edge edge, const QSizeF &outputSize);

    /**
     * Directional focus support. Returns the window in the requested direction
     * relative to @p from, or nullptr if there is no window in that direction.
     * If @p from is nullptr, returns the primary/first window.
     */
    enum class FocusDirection {
        Left,
        Right,
        Up,
        Down,
    };
    virtual Window *windowInDirection(Window *from, FocusDirection direction) const { Q_UNUSED(from) Q_UNUSED(direction) return nullptr; }

Q_SIGNALS:
    /**
     * Emitted when the layout geometry changes and the scene may need update.
     */
    void layoutChanged();
};

} // namespace KWin
