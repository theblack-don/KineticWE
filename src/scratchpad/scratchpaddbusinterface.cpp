/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KineticWE contributors
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "scratchpaddbusinterface.h"

#include "scratchpadcontroller.h"
#include "window.h"

namespace KWin
{

static QString padName(const QString &name)
{
    return name.isEmpty() ? QStringLiteral("default") : name;
}

ScratchpadDBusInterface::ScratchpadDBusInterface(ScratchpadController *controller, QObject *parent)
    : QObject(parent)
    , m_controller(controller)
{
}

void ScratchpadDBusInterface::toggle(const QString &name)
{
    if (m_controller && m_controller->isEnabled()) {
        m_controller->toggle(padName(name));
    }
}

void ScratchpadDBusInterface::moveActiveToPad(const QString &name)
{
    if (m_controller && m_controller->isEnabled()) {
        m_controller->moveActiveToPad(padName(name));
    }
}

void ScratchpadDBusInterface::removeActive()
{
    if (m_controller && m_controller->isEnabled()) {
        m_controller->removeActive();
    }
}

void ScratchpadDBusInterface::cycle(const QString &name)
{
    if (m_controller && m_controller->isEnabled()) {
        m_controller->cycle(padName(name));
    }
}

QStringList ScratchpadDBusInterface::list() const
{
    if (!m_controller) {
        return {};
    }
    QStringList names = m_controller->padNames();
    names.sort();
    return names;
}

QStringList ScratchpadDBusInterface::members(const QString &name) const
{
    QStringList captions;
    if (!m_controller || !m_controller->isEnabled()) {
        return captions;
    }
    const QList<Window *> windows = m_controller->members(padName(name));
    captions.reserve(windows.size());
    for (const Window *window : windows) {
        captions.append(window->caption());
    }
    return captions;
}

} // namespace KWin
