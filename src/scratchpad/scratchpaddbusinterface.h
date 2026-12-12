/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KineticWE contributors
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

namespace KWin
{

class ScratchpadController;

/**
 * D-Bus bridge for native scratchpads.
 *
 * Registered on the session bus at /Scratchpad (interface
 * org.kde.KWin.Scratchpad) so scripts and the shell can drive pads. An empty
 * pad name means the "default" pad.
 */
class ScratchpadDBusInterface : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.KWin.Scratchpad")

public:
    explicit ScratchpadDBusInterface(ScratchpadController *controller, QObject *parent = nullptr);

public Q_SLOTS:
    /**
     * Show the pad here, or hide it if it is already shown here.
     */
    Q_SCRIPTABLE void toggle(const QString &name);

    /**
     * Move the active window into the pad.
     */
    Q_SCRIPTABLE void moveActiveToPad(const QString &name);

    /**
     * Restore the active pad window (or the last focused window of the
     * visible pad) to normal.
     */
    Q_SCRIPTABLE void removeActive();

    /**
     * Show the pad, or show its next window if it is already shown here.
     */
    Q_SCRIPTABLE void cycle(const QString &name);

    /**
     * Names of all pads, including "default".
     */
    Q_SCRIPTABLE QStringList list() const;

    /**
     * Captions of the pad's member windows, in insertion order.
     */
    Q_SCRIPTABLE QStringList members(const QString &name) const;

private:
    ScratchpadController *m_controller;
};

} // namespace KWin
