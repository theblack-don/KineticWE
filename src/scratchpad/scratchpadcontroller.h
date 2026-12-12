/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KineticWE contributors
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/rect.h"
#include "effect/globals.h"
#include "kwin_export.h"

#include <KConfigWatcher>
#include <KSharedConfig>

#include <QHash>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>

class QAction;

namespace KWin
{

class LogicalOutput;
class ScratchpadDBusInterface;
class VirtualDesktop;
class Window;
class Workspace;

/**
 * Native scratchpads.
 *
 * A scratchpad ("pad") is a named set of windows that are hidden (minimised)
 * together and summoned together onto the output under the pointer. Pad
 * windows carry Window::isScratchpadWindow(), which keeps them out of tiling
 * layouts; their TilingState is left untouched so they re-join tiling via
 * TilingController::rejoinLayout() when they leave the pad.
 *
 * Direct transients (dialogs) of pad members are adopted along with their
 * parent: they hide and show with it but are not members themselves, so
 * they are not cycled through.
 *
 * Restart safety: on Wayland all state dies with the clients, so nothing is
 * persisted and nothing needs restoring on startup.
 */
class KWIN_EXPORT ScratchpadController : public QObject
{
    Q_OBJECT

public:
    explicit ScratchpadController(Workspace *ws);
    ~ScratchpadController() override;

    /**
     * Adds @p window to @p pad. A window already in another pad is moved
     * between pads. If the pad is currently visible the window stays shown
     * (on the pad's output) and is focused; otherwise it is hidden.
     */
    void moveToPad(Window *window, const QString &pad = QStringLiteral("default"));
    void moveActiveToPad(const QString &pad = QStringLiteral("default"));
    /**
     * Restores @p window (and the transients adopted with it) to its saved
     * desktops/output/maximize state, lets it re-join tiling and activates it.
     */
    void removeFromPad(Window *window);
    /**
     * Removes the active window if it belongs to a pad. Otherwise removes
     * the last focused member of the first visible pad, if any.
     */
    void removeActive();
    /**
     * Shows @p pad if it is hidden, hides it if it is visible.
     */
    void toggle(const QString &pad = QStringLiteral("default"));
    /**
     * Shows @p pad if it is hidden. If it is visible with more than one
     * member, hides the focused member and shows the next one (insertion
     * order, wrapping). Once used, cycling therefore shows one window at a
     * time.
     */
    void cycle(const QString &pad = QStringLiteral("default"));

    QStringList padNames() const;
    bool isVisible(const QString &pad) const;
    QList<Window *> members(const QString &pad) const;
    void ensurePad(const QString &name);

    /**
     * Called at the top of Workspace::activateWindow(). Returns true if the
     * activation was consumed (the pad was shown, which activates the window
     * through the internal, guarded path).
     */
    bool handleActivation(Window *window, bool force = false);

    /**
     * Called by Workspace for every newly managed window.
     */
    void onWindowAdded(Window *window);

    /**
     * (Re)loads named pads from [Scratchpad][Pad <name>] in kineticwe.kwe:
     * creates new pads, releases the windows of pads that were removed, and
     * updates the per-pad global shortcuts.
     */
    void reconfigure();

    /**
     * [Scratchpad] Enabled. While disabled every action is a no-op, pads are
     * empty and no window is auto-admitted.
     */
    bool isEnabled() const;

private:
    struct Pad
    {
        QString name;
        QList<QPointer<Window>> members;
        QPointer<Window> lastFocused;
        QPointer<Window> previousFocus;
        bool visible = false;
        QPointer<LogicalOutput> output;
    };

    struct Entry
    {
        QString pad;
        QList<VirtualDesktop *> savedDesktops; // compared only, never dereferenced unless still known
        QPointer<LogicalOutput> savedOutput;
        MaximizeMode savedMaximize = MaximizeRestore;
        bool savedSkipTaskbar = false;
        bool savedSkipSwitcher = false;
        RectF savedGeometry;
        bool hasGeometry = false;
        // Output the saved geometry was recorded on, used to translate it
        // when the pad is summoned onto another output.
        QPointer<LogicalOutput> geometryOutput;
        // Set for adopted transients: the member they follow.
        QPointer<Window> parent;
    };

    static bool isAdmissible(const Window *window);
    // @p maximize and @p geometry are the state captured before the window
    // was unmaximised/unfullscreened.
    void admit(Window *window, const QString &pad, Window *parent, MaximizeMode maximize, const RectF &geometry);
    void admit(Window *window, const QString &pad, Window *parent);
    // True if @p pad is shown on the output under the pointer and that
    // output's current desktop.
    bool isVisibleHere(const Pad &pad) const;
    Pad *visiblePadHere();
    void adoptTransients(Window *window, const QString &pad, int depth);
    void release(Window *window, bool activate);
    QList<Window *> adoptedTransients(const Window *parent) const;

    void show(Pad &pad, Window *focus, bool force);
    void hide(Pad &pad);
    void hideWindow(Window *window);
    void showWindow(Window *window, LogicalOutput *output, VirtualDesktop *desktop, bool place);
    void activateInternal(Window *window, bool force);
    LogicalOutput *targetOutput(const Pad &pad) const;
    Pad *padOf(Window *window);

    void onWindowActivated(Window *window);
    void onWindowRemoved(Window *window);
    void onOutputRemoved(const LogicalOutput *output);

    // Named pad whose MatchAppId matches @p window (first in sorted name
    // order), or an empty string.
    QString matchingPad(const Window *window) const;
    // Auto-admits @p window if it matches a pad and was never in a pad.
    // Returns true when the window no longer needs watching.
    bool tryAutoAdmit(Window *window);
    void stopWatching(Window *window);
    // Enabled -> disabled: releases every pad window and stops all watches,
    // keeping the pads and their shortcuts.
    void disableAll();
    void addPadShortcuts(const QString &name);
    void removePadShortcuts(const QString &name);

    Workspace *m_workspace;
    QHash<QString, Pad> m_pads;
    QHash<Window *, Entry> m_entries;
    bool m_internalActivation = false;
    bool m_enabled = true;

    ScratchpadDBusInterface *m_dbusInterface = nullptr;
    KSharedConfigPtr m_config;
    KConfigWatcher::Ptr m_configWatcher;
    // MatchAppId tokens (lower-cased) per named pad.
    QHash<QString, QStringList> m_padMatches;
    QHash<QString, QList<QAction *>> m_padActions;
    // Windows that were ever in a pad (including ones the user restored);
    // never auto-admitted again.
    QSet<Window *> m_handled;
    // Late-class connections for windows that did not match when mapped.
    QHash<Window *, QList<QMetaObject::Connection>> m_watched;
};

} // namespace KWin
