/*
    SPDX-FileCopyrightText: 2026 KineticWE contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "effect/effect.h"
#include "effect/timeline.h"

#include <KConfigWatcher>

#include <QHash>
#include <QSet>

namespace KWin
{

class LogicalOutput;

/**
 * Dims every non-exempt window on the output(s) where a scratchpad is
 * currently shown. Pad windows (Window::isScratchpadWindow()) stay at full
 * brightness. Each output fades independently between 0 (no dim) and 1
 * (full configured strength).
 */
class ScratchpadDimEffect : public Effect
{
    Q_OBJECT

public:
    ScratchpadDimEffect();
    ~ScratchpadDimEffect() override;

    void reconfigure(ReconfigureFlags flags) override;

    void prePaintScreen(ScreenPrePaintData &data) override;
    bool paintWindow(const RenderTarget &renderTarget, const RenderViewport &viewport, EffectWindow *w, int mask, const Region &deviceRegion, WindowPaintData &data) override;
    void postPaintScreen() override;

    int requestedEffectChainPosition() const override;
    bool isActive() const override;

private:
    void readConfig();
    void windowAdded(EffectWindow *w);
    void reevaluate();
    QSet<LogicalOutput *> targetOutputs() const;
    static bool isExempt(const EffectWindow *w);
    void repaintOutput(const LogicalOutput *output);

    bool m_enabled = true;
    bool m_dimEnabled = true;
    qreal m_strength = 0.3;

    // Present only while an output is dimmed or fading; dropped once it has
    // faded back to 0, so isActive() is false when nothing is dimmed.
    QHash<LogicalOutput *, TimeLine> m_outputs;
    LogicalOutput *m_paintingOutput = nullptr;

    KConfigWatcher::Ptr m_configWatcher;
};

inline int ScratchpadDimEffect::requestedEffectChainPosition() const
{
    // Same slot as diminactive (diminactive.h requestedEffectChainPosition).
    return 50;
}

inline bool ScratchpadDimEffect::isActive() const
{
    return !m_outputs.isEmpty();
}

} // namespace KWin
