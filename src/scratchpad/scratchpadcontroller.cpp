/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KineticWE contributors
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "scratchpadcontroller.h"
#include "config-kwin.h"

#include "core/output.h"
#include "cursor.h"
#include "scratchpaddbusinterface.h"
#include "tiling/tilingcontroller.h"
#include "utils/common.h"
#include "virtualdesktops.h"
#include "window.h"
#include "workspace.h"

#include <KConfigGroup>
#include <KGlobalAccel>
#include <KLocalizedString>
#include <QAction>
#include <QDBusConnection>
#include <QKeySequence>

#include <algorithm>

namespace KWin
{

static const QString s_defaultPad = QStringLiteral("default");
static const QString s_configGroup = QStringLiteral("Scratchpad");
static const QString s_padGroupPrefix = QStringLiteral("Pad ");

// Maximum transient chain depth adopted with a member.
static constexpr int s_maxTransientDepth = 3;

ScratchpadController::ScratchpadController(Workspace *ws)
    : QObject(ws)
    , m_workspace(ws)
{
    ensurePad(s_defaultPad);

    connect(m_workspace, &Workspace::windowActivated, this, &ScratchpadController::onWindowActivated);
    connect(m_workspace, &Workspace::windowRemoved, this, &ScratchpadController::onWindowRemoved);
    connect(m_workspace, &Workspace::outputRemoved, this, &ScratchpadController::onOutputRemoved);

    // Same pattern as TilingController: the object becomes reachable once
    // DBusInterface acquires the org.kde.KWin service name.
    m_dbusInterface = new ScratchpadDBusInterface(this, this);
    QDBusConnection::sessionBus().registerObject(QStringLiteral("/Scratchpad"), m_dbusInterface,
                                                 QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals);

    reconfigure();

    // Watch kineticwe.kwe so named pads apply live, mirroring the
    // TilingController [Tiling] watcher.
    m_config = KSharedConfig::openConfig(KWIN_CONFIG);
    m_configWatcher = KConfigWatcher::create(m_config);
    connect(m_configWatcher.data(), &KConfigWatcher::configChanged,
            this, [this](const KConfigGroup &group, const QByteArrayList &) {
        if (group.name() == s_configGroup || group.parent().name() == s_configGroup) {
            reconfigure();
        }
    });
}

void ScratchpadController::reconfigure()
{
    KSharedConfigPtr config = KSharedConfig::openConfig(KWIN_CONFIG);
    config->reparseConfiguration();
    const KConfigGroup root(config, s_configGroup);

    // [Scratchpad] keys are read in three places; keep the defaults in sync:
    //   - ScratchpadController (here): Enabled=true
    //   - scratchpaddim effect: Enabled=true, DimEnabled=true, DimStrength=30
    //   - kinetic-settings scratchpad_page.cpp (settings UI)
    const bool wasEnabled = m_enabled;
    m_enabled = root.readEntry("Enabled", true);
    if (wasEnabled && !m_enabled) {
        disableAll();
    }

    QHash<QString, QStringList> matches;
    const QStringList groups = root.groupList();
    for (const QString &groupName : groups) {
        if (!groupName.startsWith(s_padGroupPrefix)) {
            continue;
        }
        const QString name = groupName.mid(s_padGroupPrefix.size()).trimmed();
        if (name.isEmpty() || name == s_defaultPad) {
            qCWarning(KWIN_CORE) << "Ignoring scratchpad config group with invalid pad name:" << groupName;
            continue;
        }
        // ';'-separated, exact tokens, case-insensitive (compared lower-cased).
        QStringList tokens;
        const QStringList raw = root.group(groupName).readEntry("MatchAppId", QString()).split(QLatin1Char(';'));
        for (const QString &token : raw) {
            const QString trimmed = token.trimmed().toLower();
            if (!trimmed.isEmpty()) {
                tokens.append(trimmed);
            }
        }
        matches.insert(name, tokens);
    }

    // Drop pads that are no longer configured, restoring their windows.
    const QStringList existing = m_pads.keys();
    for (const QString &name : existing) {
        if (name == s_defaultPad || matches.contains(name)) {
            continue;
        }
        const QList<Window *> windows = members(name);
        for (Window *window : windows) {
            release(window, false);
        }
        removePadShortcuts(name);
        m_pads.remove(name);
    }

    for (auto it = matches.constBegin(); it != matches.constEnd(); ++it) {
        if (!m_pads.contains(it.key())) {
            ensurePad(it.key());
            addPadShortcuts(it.key());
        }
    }
    // While disabled the set of named pads and their shortcuts is still kept
    // in sync (so the keybinds page stays accurate), but nothing is matched.
    if (m_enabled) {
        m_padMatches = matches;
    } else {
        m_padMatches.clear();
    }
}

void ScratchpadController::disableAll()
{
    // Restore every pad window normally (no activation), the same path
    // removed pads use. Pads and their named-pad shortcuts are kept.
    const QStringList names = m_pads.keys();
    for (const QString &name : names) {
        const QList<Window *> windows = members(name);
        for (Window *window : windows) {
            release(window, false);
        }
    }
    // Adopted transients are released with their parent; drop any leftovers.
    const QList<Window *> leftovers = m_entries.keys();
    for (Window *window : leftovers) {
        release(window, false);
    }
    for (Pad &pad : m_pads) {
        pad.members.clear();
        pad.visible = false;
        pad.lastFocused = nullptr;
        pad.previousFocus = nullptr;
        pad.output = nullptr;
    }
    m_padMatches.clear();
    const QList<Window *> watched = m_watched.keys();
    for (Window *window : watched) {
        stopWatching(window);
    }
}

bool ScratchpadController::isEnabled() const
{
    return m_enabled;
}

void ScratchpadController::addPadShortcuts(const QString &name)
{
    // Dynamic actions, as for per-window shortcuts in
    // Workspace::windowShortcutUpdated(); no default key.
    auto makeAction = [this](const QString &objectName, const QString &text) {
        QAction *action = new QAction(this);
        action->setProperty("componentName", QStringLiteral("kineticwe"));
        action->setObjectName(objectName);
        action->setText(text);
        KGlobalAccel::setGlobalShortcut(action, QList<QKeySequence>{QKeySequence()});
        return action;
    };

    QAction *toggleAction = makeAction(QStringLiteral("Scratchpad Toggle %1").arg(name),
                                       i18n("Toggle Scratchpad: %1", name));
    connect(toggleAction, &QAction::triggered, this, [this, name]() {
        toggle(name);
    });
    QAction *moveAction = makeAction(QStringLiteral("Window to Scratchpad %1").arg(name),
                                     i18n("Move Window to Scratchpad: %1", name));
    connect(moveAction, &QAction::triggered, this, [this, name]() {
        moveActiveToPad(name);
    });
    m_padActions.insert(name, {toggleAction, moveAction});
}

void ScratchpadController::removePadShortcuts(const QString &name)
{
    const QList<QAction *> actions = m_padActions.take(name);
    for (QAction *action : actions) {
        KGlobalAccel::self()->removeAllShortcuts(action);
        delete action;
    }
}

QString ScratchpadController::matchingPad(const Window *window) const
{
    if (m_padMatches.isEmpty()) {
        return QString();
    }
    // Same window properties as TilingRules::isIgnored()/matching
    // (resourceClass, resourceName, desktopFileName), but exact tokens.
    QString desktopFile = window->desktopFileName().toLower();
    if (desktopFile.endsWith(QLatin1String(".desktop"))) {
        desktopFile.chop(8);
    }
    const QString resourceClass = window->resourceClass().toLower();
    const QString resourceName = window->resourceName().toLower();

    QStringList names = m_padMatches.keys();
    names.sort();
    for (const QString &name : std::as_const(names)) {
        for (const QString &token : m_padMatches.value(name)) {
            if (token == desktopFile || token == resourceClass || token == resourceName) {
                return name;
            }
        }
    }
    return QString();
}

// Returns true (stop watching) when disabled; watches are not restarted.
bool ScratchpadController::tryAutoAdmit(Window *window)
{
    if (!m_enabled || !window || window->isDeleted() || m_handled.contains(window) || m_entries.contains(window)) {
        return true;
    }
    if (window->transientFor() || !isAdmissible(window)) {
        return true;
    }
    const QString pad = matchingPad(window);
    if (pad.isEmpty()) {
        return false;
    }
    moveToPad(window, pad);
    return true;
}

void ScratchpadController::stopWatching(Window *window)
{
    const QList<QMetaObject::Connection> connections = m_watched.take(window);
    for (const QMetaObject::Connection &connection : connections) {
        disconnect(connection);
    }
}

ScratchpadController::~ScratchpadController() = default;

void ScratchpadController::ensurePad(const QString &name)
{
    if (name.isEmpty() || m_pads.contains(name)) {
        return;
    }
    Pad pad;
    pad.name = name;
    m_pads.insert(name, pad);
}

QStringList ScratchpadController::padNames() const
{
    return m_pads.keys();
}

bool ScratchpadController::isVisible(const QString &pad) const
{
    auto it = m_pads.constFind(pad);
    return it != m_pads.constEnd() && it->visible;
}

QList<Window *> ScratchpadController::members(const QString &pad) const
{
    QList<Window *> result;
    auto it = m_pads.constFind(pad);
    if (it == m_pads.constEnd()) {
        return result;
    }
    for (const QPointer<Window> &window : it->members) {
        if (window) {
            result.append(window);
        }
    }
    return result;
}

ScratchpadController::Pad *ScratchpadController::padOf(Window *window)
{
    auto entry = m_entries.constFind(window);
    if (entry == m_entries.constEnd()) {
        return nullptr;
    }
    auto pad = m_pads.find(entry->pad);
    return pad == m_pads.end() ? nullptr : &pad.value();
}

bool ScratchpadController::isAdmissible(const Window *window)
{
    return window && window->isClient() && !window->isDeleted() && !window->isUnmanaged()
        && !window->isSpecialWindow() && !window->isPopupWindow() && window->isMinimizable();
}

QList<Window *> ScratchpadController::adoptedTransients(const Window *parent) const
{
    QList<Window *> result;
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
        if (it->parent && it->parent == parent) {
            result.append(it.key());
        }
    }
    return result;
}

void ScratchpadController::moveActiveToPad(const QString &pad)
{
    if (!m_enabled) {
        return;
    }
    moveToPad(m_workspace->activeWindow(), pad);
}

void ScratchpadController::moveToPad(Window *window, const QString &padName)
{
    if (!m_enabled || !m_pads.contains(padName) || !isAdmissible(window)) {
        return;
    }
    // Once in a pad, never auto-admitted again (so a restore sticks).
    m_handled.insert(window);
    stopWatching(window);

    auto existing = m_entries.find(window);
    if (existing != m_entries.end()) {
        if (existing->parent) {
            // Adopted transients follow their parent; they are not moved on
            // their own.
            return;
        }
        if (existing->pad == padName) {
            return;
        }
        // Move between pads: keep the saved state, just switch membership
        // and match the new pad's visibility.
        if (Pad *old = padOf(window)) {
            old->members.removeAll(window);
            if (old->lastFocused == window) {
                old->lastFocused = nullptr;
            }
        }
        const QList<Window *> transients = adoptedTransients(window);
        existing->pad = padName;
        for (Window *transient : transients) {
            m_entries[transient].pad = padName;
        }
        Pad &pad = m_pads[padName];
        pad.members.append(window);
        if (pad.visible) {
            LogicalOutput *output = targetOutput(pad);
            showWindow(window, output, VirtualDesktopManager::self()->currentDesktop(output), true);
            activateInternal(window, false);
        } else {
            hideWindow(window);
        }
        return;
    }

    // Capture state before any change. For a maximised/fullscreen window the
    // floating geometry is its restore geometry: frameGeometry() may still be
    // the maximised size until the client acks the unmaximise configure.
    const MaximizeMode savedMaximize = window->maximizeMode();
    RectF savedGeometry = window->frameGeometry();
    if (savedMaximize != MaximizeRestore && !window->geometryRestore().isEmpty()) {
        savedGeometry = window->geometryRestore();
    } else if (window->isFullScreen() && !window->fullscreenGeometryRestore().isEmpty()) {
        savedGeometry = window->fullscreenGeometryRestore();
    }

    // Flag first so tiling vacates the window now and does not re-adopt it
    // from onWindowMaximizedChanged() when it is unmaximised below.
    window->setScratchpadWindow(true);
    if (window->isFullScreen()) {
        window->setFullScreen(false);
    }
    if (savedMaximize != MaximizeRestore) {
        window->maximize(MaximizeRestore);
    }

    admit(window, padName, nullptr, savedMaximize, savedGeometry);
    m_pads[padName].members.append(window);
    adoptTransients(window, padName, 1);

    Pad &pad = m_pads[padName];
    if (pad.visible) {
        // Decision: adding to a visible pad keeps the window shown on the
        // pad's output and focuses it, rather than hiding it.
        LogicalOutput *output = targetOutput(pad);
        showWindow(window, output, VirtualDesktopManager::self()->currentDesktop(output), true);
        activateInternal(window, false);
    } else {
        hideWindow(window);
    }
}

void ScratchpadController::admit(Window *window, const QString &pad, Window *parent)
{
    admit(window, pad, parent, window->maximizeMode(), window->frameGeometry());
}

void ScratchpadController::admit(Window *window, const QString &pad, Window *parent, MaximizeMode maximize, const RectF &geometry)
{
    Entry entry;
    entry.pad = pad;
    entry.savedDesktops = window->desktops();
    entry.savedOutput = window->output();
    entry.savedMaximize = maximize;
    entry.savedSkipTaskbar = window->skipTaskbar();
    entry.savedSkipSwitcher = window->skipSwitcher();
    entry.savedGeometry = geometry;
    entry.hasGeometry = true;
    entry.geometryOutput = window->output();
    entry.parent = parent;
    m_entries.insert(window, entry);

    // Tiling vacates the window in response to this flag (no-op if the
    // caller already set it).
    window->setScratchpadWindow(true);
    window->setSkipTaskbar(true);
    window->setSkipSwitcher(true);
}

void ScratchpadController::adoptTransients(Window *window, const QString &pad, int depth)
{
    if (depth > s_maxTransientDepth) {
        return;
    }
    const QList<Window *> transients = window->transients();
    for (Window *transient : transients) {
        if (transient == window || m_entries.contains(transient) || !isAdmissible(transient)) {
            continue;
        }
        admit(transient, pad, window);
        adoptTransients(transient, pad, depth + 1);
    }
}

void ScratchpadController::removeActive()
{
    if (!m_enabled) {
        return;
    }
    Window *active = m_workspace->activeWindow();
    if (active && m_entries.contains(active)) {
        removeFromPad(active);
        return;
    }
    // Prefer the pad visible on the output under the pointer; QHash order is
    // unspecified, so only fall back to any visible pad after that.
    if (Pad *pad = visiblePadHere(); pad && pad->lastFocused) {
        removeFromPad(pad->lastFocused);
        return;
    }
    for (const Pad &pad : std::as_const(m_pads)) {
        if (pad.visible && pad.lastFocused) {
            removeFromPad(pad.lastFocused);
            return;
        }
    }
}

bool ScratchpadController::isVisibleHere(const Pad &pad) const
{
    if (!pad.visible) {
        return false;
    }
    LogicalOutput *output = targetOutput(pad);
    if (!output || pad.output != output) {
        return false;
    }
    // Desktops are per output: compare against this output's current one.
    VirtualDesktop *desktop = VirtualDesktopManager::self()->currentDesktop(output);
    return std::any_of(pad.members.cbegin(), pad.members.cend(), [desktop](const QPointer<Window> &member) {
        return member && !member->isMinimized() && member->isOnDesktop(desktop);
    });
}

ScratchpadController::Pad *ScratchpadController::visiblePadHere()
{
    for (Pad &pad : m_pads) {
        if (isVisibleHere(pad)) {
            return &pad;
        }
    }
    return nullptr;
}

void ScratchpadController::removeFromPad(Window *window)
{
    auto it = m_entries.constFind(window);
    if (it == m_entries.constEnd()) {
        return;
    }
    // Removing an adopted transient on its own releases just that window.
    release(window, true);
}

void ScratchpadController::release(Window *window, bool activate)
{
    auto it = m_entries.find(window);
    if (it == m_entries.end()) {
        return;
    }
    const Entry entry = it.value();
    m_entries.erase(it);

    // Release adopted transients first (without activating them).
    const QList<Window *> transients = adoptedTransients(window);
    for (Window *transient : transients) {
        release(transient, false);
    }

    auto padIt = m_pads.find(entry.pad);
    if (padIt != m_pads.end()) {
        Pad &pad = padIt.value();
        pad.members.removeAll(window);
        if (pad.lastFocused == window) {
            pad.lastFocused = nullptr;
            if (!pad.members.isEmpty()) {
                pad.lastFocused = pad.members.constLast();
            }
        }
        if (pad.members.isEmpty()) {
            pad.visible = false;
            pad.previousFocus = nullptr;
        }
    }

    if (window->isDeleted()) {
        return;
    }

    window->setScratchpadWindow(false);
    window->setSkipTaskbar(entry.savedSkipTaskbar);
    window->setSkipSwitcher(entry.savedSkipSwitcher);

    LogicalOutput *output = entry.savedOutput ? entry.savedOutput.data() : m_workspace->activeOutput();
    window->sendToOutput(output);

    const QList<VirtualDesktop *> known = VirtualDesktopManager::self()->desktops();
    QList<VirtualDesktop *> desktops;
    for (VirtualDesktop *desktop : entry.savedDesktops) {
        if (known.contains(desktop)) {
            desktops.append(desktop);
        }
    }
    if (desktops.isEmpty() && !entry.savedDesktops.isEmpty()) {
        desktops = {VirtualDesktopManager::self()->currentDesktop(output)};
    }
    if (!desktops.isEmpty()) {
        window->setDesktops(desktops);
    } else {
        // Saved as on-all-desktops (empty list).
        window->setOnAllDesktops(true);
    }

    window->setMinimized(false);

    if (entry.savedMaximize != MaximizeRestore) {
        // A maximised window does not tile; skip rejoinLayout() (it does not
        // check the maximise state).
        window->maximize(entry.savedMaximize);
    } else if (TilingController *tiling = m_workspace->tilingController()) {
        tiling->rejoinLayout(window);
    }

    if (activate) {
        activateInternal(window, true);
    }
}

LogicalOutput *ScratchpadController::targetOutput(const Pad &pad) const
{
    Q_UNUSED(pad)
    // Always summon onto the output under the pointer.
    LogicalOutput *output = m_workspace->outputAt(Cursors::self()->mouse()->pos());
    return output ? output : m_workspace->activeOutput();
}

void ScratchpadController::showWindow(Window *window, LogicalOutput *output, VirtualDesktop *desktop, bool place)
{
    if (!window || window->isDeleted() || !output) {
        return;
    }
    window->sendToOutput(output);
    if (desktop) {
        window->setDesktops({desktop});
    }

    if (place) {
        auto it = m_entries.find(window);
        const RectF area = m_workspace->clientArea(PlacementArea, window, output);
        RectF geometry = window->frameGeometry();
        if (it != m_entries.end() && it->hasGeometry) {
            geometry = it->savedGeometry;
            if (it->geometryOutput && it->geometryOutput != output) {
                // Keep the position relative to the work area.
                const RectF oldArea = m_workspace->clientArea(PlacementArea, window, it->geometryOutput.data());
                geometry = geometry.translated(area.topLeft() - oldArea.topLeft());
            }
        } else {
            geometry.moveCenter(area.center());
        }
        geometry.setWidth(std::min(geometry.width(), area.width()));
        geometry.setHeight(std::min(geometry.height(), area.height()));
        geometry = window->keepInArea(geometry, area);
        window->moveResize(geometry);
    }

    window->setMinimized(false);
    m_workspace->raiseWindow(window);
}

void ScratchpadController::hideWindow(Window *window)
{
    if (!window || window->isDeleted()) {
        return;
    }
    auto it = m_entries.find(window);
    if (it != m_entries.end() && !window->isMinimized()) {
        it->savedGeometry = window->frameGeometry();
        it->hasGeometry = true;
        it->geometryOutput = window->output();
    }
    // Transients are minimised with their parent by
    // Workspace::updateMinimizedOfTransients(); minimise adopted ones
    // explicitly too so the state is deterministic.
    for (Window *transient : adoptedTransients(window)) {
        hideWindow(transient);
    }
    window->setMinimized(true);
}

void ScratchpadController::activateInternal(Window *window, bool force)
{
    if (!window || window->isDeleted()) {
        return;
    }
    const bool wasInternal = m_internalActivation;
    m_internalActivation = true;
    m_workspace->activateWindow(window, force);
    m_internalActivation = wasInternal;
}

void ScratchpadController::show(Pad &pad, Window *focus, bool force)
{
    LogicalOutput *output = targetOutput(pad);
    if (!output) {
        return;
    }
    VirtualDesktop *desktop = VirtualDesktopManager::self()->currentDesktop(output);

    Window *active = m_workspace->activeWindow();
    if (active && !pad.members.contains(active)) {
        pad.previousFocus = active;
    }

    const QList<QPointer<Window>> snapshot = pad.members;
    for (const QPointer<Window> &member : snapshot) {
        if (!member) {
            continue;
        }
        showWindow(member, output, desktop, true);
        for (Window *transient : adoptedTransients(member)) {
            showWindow(transient, output, desktop, false);
        }
    }

    pad.visible = true;
    pad.output = output;

    Window *target = focus;
    if (!target) {
        target = pad.lastFocused ? pad.lastFocused.data() : nullptr;
    }
    if (!target) {
        for (auto it = snapshot.crbegin(); it != snapshot.crend(); ++it) {
            if (*it) {
                target = *it;
                break;
            }
        }
    }
    activateInternal(target, force);
}

void ScratchpadController::hide(Pad &pad)
{
    Window *active = m_workspace->activeWindow();
    const bool hadFocus = active && m_entries.contains(active) && m_entries.value(active).pad == pad.name;

    // Minimising the active member makes the workspace focus the next window,
    // which may be another member that is about to be hidden; keep
    // lastFocused from being overwritten by those transient activations.
    const QPointer<Window> lastFocused = pad.lastFocused;
    const QList<QPointer<Window>> snapshot = pad.members;
    for (const QPointer<Window> &member : snapshot) {
        hideWindow(member);
    }
    pad.lastFocused = lastFocused;
    pad.visible = false;

    // Minimising the active window already lets the workspace pick a new
    // one (activateNextWindow()); prefer the window focused before the pad
    // was shown when it is still usable.
    if (hadFocus && pad.previousFocus && !pad.previousFocus->isDeleted()
        && !pad.previousFocus->isMinimized() && !m_entries.contains(pad.previousFocus)) {
        activateInternal(pad.previousFocus, false);
    }
    pad.previousFocus = nullptr;
}

void ScratchpadController::toggle(const QString &padName)
{
    auto it = m_pads.find(padName);
    if (!m_enabled || it == m_pads.end()) {
        return;
    }
    // A pad shown on another output/desktop is brought here instead of being
    // hidden where the user cannot see it. show() only records previousFocus
    // for a non-member active window, so it is not overwritten by a member.
    if (isVisibleHere(it.value())) {
        hide(it.value());
    } else if (!members(padName).isEmpty()) {
        show(it.value(), nullptr, true);
    }
}

void ScratchpadController::cycle(const QString &padName)
{
    auto it = m_pads.find(padName);
    if (!m_enabled || it == m_pads.end()) {
        return;
    }
    Pad &pad = it.value();
    const QList<Window *> live = members(padName);
    if (live.isEmpty()) {
        return;
    }
    if (!isVisibleHere(pad)) {
        // Hidden, or shown on another output/desktop: bring it here.
        show(pad, nullptr, true);
        return;
    }
    if (live.size() == 1) {
        activateInternal(live.constFirst(), true);
        return;
    }

    Window *current = pad.lastFocused ? pad.lastFocused.data() : live.constLast();
    const int index = live.indexOf(current);
    Window *next = live.at((index + 1) % live.size());

    LogicalOutput *output = targetOutput(pad);
    VirtualDesktop *desktop = VirtualDesktopManager::self()->currentDesktop(output);
    showWindow(next, output, desktop, true);
    for (Window *transient : adoptedTransients(next)) {
        showWindow(transient, output, desktop, false);
    }
    activateInternal(next, true);
    if (current && current != next) {
        hideWindow(current);
    }
    pad.output = output;
}

bool ScratchpadController::handleActivation(Window *window, bool force)
{
    if (!m_enabled || m_internalActivation || !window) {
        return false;
    }
    auto it = m_entries.constFind(window);
    if (it == m_entries.constEnd()) {
        return false;
    }
    Pad *pad = padOf(window);
    if (!pad) {
        return false;
    }
    if (!pad->visible) {
        show(*pad, window, force);
        return true;
    }
    if (window->isMinimized()) {
        // Visible pad in cycle mode: bring just this member up.
        LogicalOutput *output = targetOutput(*pad);
        VirtualDesktop *desktop = VirtualDesktopManager::self()->currentDesktop(output);
        Window *member = it->parent ? it->parent.data() : window;
        if (member) {
            showWindow(member, output, desktop, true);
            for (Window *transient : adoptedTransients(member)) {
                showWindow(transient, output, desktop, false);
            }
        }
        activateInternal(window, force);
        return true;
    }
    return false;
}

void ScratchpadController::onWindowAdded(Window *window)
{
    if (!m_enabled || !window || m_entries.contains(window) || !isAdmissible(window)) {
        return;
    }
    Window *parent = window->transientFor();
    if (!parent) {
        // Auto-admit by MatchAppId. This runs before Workspace's activation
        // block for new windows, which skips minimised windows, so a matched
        // window starts hidden. If the class/app id is not known yet, retry
        // when it arrives.
        if (!tryAutoAdmit(window) && !m_watched.contains(window)) {
            auto retry = [this, window]() {
                if (tryAutoAdmit(window)) {
                    stopWatching(window);
                }
            };
            m_watched.insert(window, {
                                         connect(window, &Window::windowClassChanged, this, retry),
                                         connect(window, &Window::desktopFileNameChanged, this, retry),
                                     });
        }
        return;
    }
    if (!m_entries.contains(parent)) {
        return;
    }
    // Bound the adoption depth by walking up to the member.
    int depth = 1;
    for (Window *p = parent; p && m_entries.value(p).parent; p = m_entries.value(p).parent) {
        if (++depth > s_maxTransientDepth) {
            return;
        }
    }
    const QString padName = m_entries.value(parent).pad;
    admit(window, padName, parent);
    if (!isVisible(padName) || parent->isMinimized()) {
        hideWindow(window);
    }
}

void ScratchpadController::onWindowActivated(Window *window)
{
    if (!window) {
        return;
    }
    auto it = m_entries.constFind(window);
    if (it == m_entries.constEnd()) {
        return;
    }
    Window *member = it->parent ? it->parent.data() : window;
    if (Pad *pad = padOf(window); pad && member) {
        pad->lastFocused = member;
    }
}

void ScratchpadController::onWindowRemoved(Window *window)
{
    m_handled.remove(window);
    stopWatching(window);

    auto it = m_entries.find(window);
    if (it == m_entries.end()) {
        return;
    }
    const QString padName = it->pad;
    m_entries.erase(it);

    // Transients that outlive their parent are released back to normal.
    for (Window *transient : adoptedTransients(window)) {
        release(transient, false);
    }

    auto padIt = m_pads.find(padName);
    if (padIt == m_pads.end()) {
        return;
    }
    Pad &pad = padIt.value();
    pad.members.removeAll(window);
    if (pad.lastFocused == window) {
        pad.lastFocused = nullptr;
    }
    if (pad.visible) {
        const bool anyShown = std::any_of(pad.members.cbegin(), pad.members.cend(), [](const QPointer<Window> &member) {
            return member && !member->isMinimized();
        });
        if (!anyShown) {
            pad.visible = false;
            pad.previousFocus = nullptr;
        }
    }
}

void ScratchpadController::onOutputRemoved(const LogicalOutput *output)
{
    LogicalOutput *fallback = m_workspace->activeOutput();
    if (fallback == output) {
        fallback = nullptr;
    }
    for (Pad &pad : m_pads) {
        if (pad.output != output) {
            continue;
        }
        pad.output = nullptr;
        if (!pad.visible || !fallback) {
            continue;
        }
        const QList<QPointer<Window>> snapshot = pad.members;
        for (const QPointer<Window> &member : snapshot) {
            if (member && !member->isDeleted() && !member->isMinimized() && member->output() == output) {
                showWindow(member, fallback, VirtualDesktopManager::self()->currentDesktop(fallback), true);
            }
        }
    }
}

} // namespace KWin
