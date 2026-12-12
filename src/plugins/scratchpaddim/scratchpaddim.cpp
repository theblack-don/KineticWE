/*
    SPDX-FileCopyrightText: 2026 KineticWE contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "scratchpaddim.h"

#include "config-kwin.h"
#include "core/output.h"
#include "effect/effecthandler.h"
#include "window.h"

#include <KConfigGroup>
#include <KSharedConfig>

#include <algorithm>

using namespace std::chrono_literals;

namespace KWin
{

/*
 * [Scratchpad] keys in kineticwe.kwe (KWIN_CONFIG) are read in three places:
 *   - ScratchpadController   (src/scratchpad/scratchpadcontroller.cpp)
 *   - ScratchpadDimEffect    (this file)
 *   - kinetic-settings       (scratchpad_page.cpp)
 * Defaults must stay in sync across all three:
 *   Enabled=true, DimEnabled=true, DimStrength=30 (percent, clamped 0..80).
 */
static const QString s_configGroup = QStringLiteral("Scratchpad");
static constexpr int s_defaultDimStrength = 30;
static constexpr int s_maxDimStrength = 80;

ScratchpadDimEffect::ScratchpadDimEffect()
{
    readConfig();

    m_configWatcher = KConfigWatcher::create(KSharedConfig::openConfig(KWIN_CONFIG));
    connect(m_configWatcher.data(), &KConfigWatcher::configChanged,
            this, [this](const KConfigGroup &group, const QByteArrayList &) {
        if (group.name() == s_configGroup) {
            readConfig();
        }
    });

    connect(effects, &EffectsHandler::windowAdded, this, &ScratchpadDimEffect::windowAdded);
    connect(effects, &EffectsHandler::windowClosed, this, &ScratchpadDimEffect::reevaluate);
    connect(effects, &EffectsHandler::windowDeleted, this, &ScratchpadDimEffect::reevaluate);
    connect(effects, &EffectsHandler::stackingOrderChanged, this, &ScratchpadDimEffect::reevaluate);
    connect(effects, &EffectsHandler::desktopChanged, this, &ScratchpadDimEffect::reevaluate);
    connect(effects, &EffectsHandler::activeFullScreenEffectChanged, this, &ScratchpadDimEffect::reevaluate);
    connect(effects, &EffectsHandler::screenLockingChanged, this, &ScratchpadDimEffect::reevaluate);
    connect(effects, &EffectsHandler::screenRemoved, this, [this](LogicalOutput *output) {
        m_outputs.remove(output);
        if (m_paintingOutput == output) {
            m_paintingOutput = nullptr;
        }
    });

    const auto windows = effects->stackingOrder();
    for (EffectWindow *window : windows) {
        windowAdded(window);
    }

    reevaluate();
}

ScratchpadDimEffect::~ScratchpadDimEffect()
{
}

void ScratchpadDimEffect::reconfigure(ReconfigureFlags flags)
{
    Q_UNUSED(flags)
    readConfig();
}

void ScratchpadDimEffect::readConfig()
{
    KSharedConfigPtr config = KSharedConfig::openConfig(KWIN_CONFIG);
    config->reparseConfiguration();
    const KConfigGroup group(config, s_configGroup);

    m_enabled = group.readEntry("Enabled", true);
    m_dimEnabled = group.readEntry("DimEnabled", true);
    m_strength = std::clamp(group.readEntry("DimStrength", s_defaultDimStrength), 0, s_maxDimStrength) / 100.0;

    // Strength changes must repaint already-dimmed outputs; on/off changes
    // start or stop fades.
    for (auto it = m_outputs.cbegin(); it != m_outputs.cend(); ++it) {
        repaintOutput(it.key());
    }
    reevaluate();
}

void ScratchpadDimEffect::windowAdded(EffectWindow *w)
{
    // Pad show/hide is a minimise toggle (hidden pads are minimised), so
    // minimizedChanged is the primary trigger. Desktop/output moves of a
    // visible pad are covered by windowDesktopsChanged and
    // windowFrameGeometryChanged (output follows geometry).
    connect(w, &EffectWindow::minimizedChanged, this, &ScratchpadDimEffect::reevaluate);
    connect(w, &EffectWindow::windowDesktopsChanged, this, &ScratchpadDimEffect::reevaluate);
    connect(w, &EffectWindow::windowFrameGeometryChanged, this, &ScratchpadDimEffect::reevaluate);
    // A window being adopted into / released from a pad does not necessarily
    // change any EffectWindow-visible state, so listen to the core flag too.
    if (Window *window = w->window()) {
        connect(window, &Window::scratchpadWindowChanged, this, &ScratchpadDimEffect::reevaluate);
    }
    reevaluate();
}

QSet<LogicalOutput *> ScratchpadDimEffect::targetOutputs() const
{
    QSet<LogicalOutput *> targets;
    if (!m_enabled || !m_dimEnabled || m_strength <= 0.0
        || effects->activeFullScreenEffect() || effects->isScreenLocked()) {
        return targets;
    }

    const auto windows = effects->stackingOrder();
    for (const EffectWindow *w : windows) {
        const Window *window = w->window();
        if (!window || !window->isScratchpadWindow() || w->isMinimized() || w->isDeleted()) {
            continue;
        }
        // Per-output virtual desktops: compare against the current desktop of
        // the pad's own output, not the global one.
        LogicalOutput *output = w->screen();
        if (!output || !w->isOnDesktop(effects->currentDesktop(output))) {
            continue;
        }
        targets.insert(output);
    }
    return targets;
}

void ScratchpadDimEffect::reevaluate()
{
    const QSet<LogicalOutput *> targets = targetOutputs();

    for (LogicalOutput *output : targets) {
        auto it = m_outputs.find(output);
        if (it == m_outputs.end()) {
            it = m_outputs.insert(output, TimeLine(animationTime(160ms), TimeLine::Forward));
            it->setEasingCurve(QEasingCurve::InOutSine);
            repaintOutput(output);
        } else if (it->direction() != TimeLine::Forward) {
            // TimeLine::setDirection() does not restart a finished timeline
            // (Strict target redirect: done() stays true, advance() no-ops,
            // value() stays pinned). Reset first, as diminactive does.
            if (it->done()) {
                it->reset();
            }
            it->setDirection(TimeLine::Forward);
            repaintOutput(output);
        }
    }

    for (auto it = m_outputs.begin(); it != m_outputs.end(); ++it) {
        if (!targets.contains(it.key()) && it->direction() != TimeLine::Backward) {
            // Same finished-timeline restart issue as above.
            if (it->done()) {
                it->reset();
            }
            it->setDirection(TimeLine::Backward);
            repaintOutput(it.key());
        }
    }
}

void ScratchpadDimEffect::repaintOutput(const LogicalOutput *output)
{
    effects->addRepaint(output->geometry());
}

void ScratchpadDimEffect::prePaintScreen(ScreenPrePaintData &data)
{
    // Catch anything the signal set missed; cheap because this only runs
    // while the effect is active.
    reevaluate();

    m_paintingOutput = data.screen;
    auto it = m_outputs.find(data.screen);
    if (it != m_outputs.end()) {
        it->advance(data.view);
    }

    effects->prePaintScreen(data);
}

bool ScratchpadDimEffect::paintWindow(const RenderTarget &renderTarget, const RenderViewport &viewport, EffectWindow *w, int mask, const Region &deviceRegion, WindowPaintData &data)
{
    // Dim by the output being painted rather than w->screen(), so a window
    // straddling two outputs is dimmed only on the pad's output.
    const auto it = m_outputs.constFind(m_paintingOutput);
    if (it != m_outputs.constEnd() && !isExempt(w)) {
        const qreal v = it->value();
        if (v > 0.0) {
            data.multiplyBrightness(1.0 - m_strength * v);
        }
    }
    return effects->paintWindow(renderTarget, viewport, w, mask, deviceRegion, data);
}

void ScratchpadDimEffect::postPaintScreen()
{
    auto it = m_outputs.find(m_paintingOutput);
    if (it != m_outputs.end()) {
        if (!it->done()) {
            repaintOutput(it.key());
        } else if (it->direction() == TimeLine::Backward) {
            // done() && Backward now really means faded back to 0. Repaint
            // once so removing the entry can never leave stale dimmed pixels.
            repaintOutput(it.key());
            m_outputs.erase(it);
        }
    }
    m_paintingOutput = nullptr;

    effects->postPaintScreen();
}

bool ScratchpadDimEffect::isExempt(const EffectWindow *w)
{
    if (const Window *window = w->window(); window && window->isScratchpadWindow()) {
        return true;
    }
    // Mirrors diminactive's exemptions for transient/overlay surfaces
    // (popups, input method), plus panels, notifications, OSDs and the lock
    // screen, which should stay legible over the dim. Desktop and fullscreen
    // windows are intentionally dimmed.
    return w->isDock()
        || w->isNotification()
        || w->isCriticalNotification()
        || w->isOnScreenDisplay()
        || w->isPopupWindow()
        || w->isInputMethod()
        || w->isLockScreen()
        || w->isOutline();
}

} // namespace KWin

#include "moc_scratchpaddim.cpp"
