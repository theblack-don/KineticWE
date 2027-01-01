/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KWin Tiling Fork

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "kwin_wayland_test.h"

#include "core/output.h"
#include "options.h"
#include "pointer_input.h"
#include "tiles/customtile.h"
#include "tiles/emergelayoutengine.h"
#include "tiles/layoutengine.h"
#include "tiles/tilemanager.h"
#include "tiling/tilingcontroller.h"
#include "tiling/tilingstate.h"
#include "virtualdesktops.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <QScopeGuard>

namespace KWin
{

/**
 * Integration tests for the Emerge strip layout engine.
 *
 * The strip has two width policies (Emerge's balanced widths and Kweri's
 * independent widths), four focus-scroll modes (Lazy, Centered, Grouped,
 * OnOverflow), minimum-size handling that applies to both policies, and the
 * return-to-open behaviour for a column that is closed again.
 */
class TilingEmergeTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void testEmergePolicyBalancesWidths();
    void testGapDoesNotLeaveVoid();
    void testKweriPolicyKeepsColumnWidths();
    void testKweriMaximizeSingleColumn();
    void testPolicySwitchRedefaultsWidths();
    void testLazyScroll();
    void testCenteredScroll();
    void testVerticalCenteredScroll();
    void testGroupedScroll();
    void testGroupedExcludesNonFittingNeighbours();
    void testOnOverflowFitsUsesLazy();
    void testOnOverflowDoesNotFitCenters();
    void testCenterGridWhenFits();
    void testAlwaysCenterSingleColumn();
    void testWidthChangeKeepsViewOffset();
    void testReturnToOnClose();
    void testMinimumHeights();
    void testVerticalMinimumSizes();
    void testTabbedByDefault();
    void testTabbedInactiveClipEmpty();
    void testContinuousStripClippedToOutput();
    void testOffscreenStackKeepsContinuousLayout();
    void testOffscreenColumnsClipToOutput();
    void testNoSidePeekIntoOuterGap();
    void testNoSidePeekVertical();
    void testFullWidthAppRuleLocksColumn();
    void testFullWidthAppRuleClip();
    void testLoneVisibleNormalFills();
    void testLoneVisibleNormalDoesNotFillBesideStraddlingFullWidth();
    void testEmergeHoverFocusFullyVisible();
    void testEmergeHoverFocusPointerGuard();
    void testStraddlerKeepsWidthAcrossFocusScroll();
    void testClipClearedOnMaximize();
    void testClipClearedOnFloatAndRemove();
    void testClipClearedOnLayoutSwitch();
    void testFullscreenClearsClip();
    void testScrollMoveKeepsClipUnchanged();
    void testStrutRespectsWorkAreaAndClipsStraddlers();
    void testOuterGapsInsetScrollingViewport();
    // Keep the multi-output cases last: the second output persists for the rest
    // of the process once configured.
    void testSecondOutputNoBleed();
    void testSecondOutputStripClipped();
    void testSecondOutputSpawnJoinsFocusedStrip();

private:
    void createTiledWindow(std::unique_ptr<KWayland::Client::Surface> *surface,
                           std::unique_ptr<Test::XdgToplevel> *shellSurface,
                           Window **window);
    void createTiledWindowWithMinSize(std::unique_ptr<KWayland::Client::Surface> *surface,
                                      std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                      Window **window, const QSize &minSize);
    void createTiledWindowWithAppId(std::unique_ptr<KWayland::Client::Surface> *surface,
                                    std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                    Window **window, const QString &appId);
    EmergeLayoutEngine *emergeEngine();

    std::unique_ptr<KWayland::Client::Surface> m_surface;
    std::unique_ptr<KWayland::Client::Surface> m_surface2;
    std::unique_ptr<KWayland::Client::Surface> m_surface3;
    std::unique_ptr<KWayland::Client::Surface> m_surface4;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface2;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface3;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface4;
    Window *m_window = nullptr;
    Window *m_window2 = nullptr;
    Window *m_window3 = nullptr;
    Window *m_window4 = nullptr;

    LogicalOutput *m_output = nullptr;
    TileManager *m_tileManager = nullptr;
    VirtualDesktop *m_desktop = nullptr;
};

void TilingEmergeTest::initTestCase()
{
    qRegisterMetaType<KWin::Window *>();
    QVERIFY(waylandServer()->init(qAppName()));

    kwinApp()->start();
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
    });
    setenv("QT_QPA_PLATFORM", "wayland", true);
}

void TilingEmergeTest::init()
{
    QVERIFY(Test::setupWaylandConnection(Test::AdditionalWaylandInterface::LayerShellV1));

    workspace()->setActiveOutput(QPoint(640, 512));
    input()->pointer()->warp(QPoint(640, 512));

    m_output = workspace()->activeOutput();
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);

    VirtualDesktopManager::self()->setCount(1);
    m_desktop = VirtualDesktopManager::self()->desktops().at(0);
    VirtualDesktopManager::self()->setCurrent(m_desktop);

    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);

    // The engine persists across test functions while the layout kind is
    // unchanged, so reset every Emerge setting to its compiled-in default for a
    // deterministic starting state.
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    // The previous test's windows are destroyed with its Wayland connection;
    // wait until the strip has actually drained before asserting on fresh state.
    QTRY_VERIFY2(engine->windows().isEmpty(), "previous test left windows in the strip");
    engine->setEmergeAxis(1); // horizontal, independent of the output aspect
    engine->setEmergeColumnPolicy(0);
    engine->setEmergeScrollMode(0);
    engine->setEmergeDefaultColumnWidth(0.5);
    engine->setEmergeMaximizeSingleColumn(false);
    engine->setEmergeCenterGridWhenFits(false);
    engine->setEmergeAlwaysCenterSingleColumn(false);
    engine->setEmergeTabbedByDefault(false);
    engine->setEmergeHoverFocusFullyVisible(false);
    engine->setEmergeWindowWidthRules({});

    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }
}

void TilingEmergeTest::cleanup()
{
    m_surface.reset();
    m_surface2.reset();
    m_surface3.reset();
    m_surface4.reset();
    m_shellSurface.reset();
    m_shellSurface2.reset();
    m_shellSurface3.reset();
    m_shellSurface4.reset();
    m_window = nullptr;
    m_window2 = nullptr;
    m_window3 = nullptr;
    m_window4 = nullptr;

    Test::destroyWaylandConnection();
}

void TilingEmergeTest::createTiledWindow(std::unique_ptr<KWayland::Client::Surface> *surface,
                                         std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                         Window **window)
{
    *surface = Test::createSurface();
    QVERIFY(*surface);
    *shellSurface = Test::createXdgToplevelSurface(surface->get());
    QVERIFY(*shellSurface);

    *window = Test::renderAndWaitForShown(surface->get(), QSize(400, 300), Qt::blue);
    QVERIFY(*window);

    QTRY_VERIFY((*window)->tilingState().mode == TilingState::Mode::Tiled);
}

void TilingEmergeTest::createTiledWindowWithMinSize(std::unique_ptr<KWayland::Client::Surface> *surface,
                                                    std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                                    Window **window, const QSize &minSize)
{
    *surface = Test::createSurface();
    QVERIFY(*surface);
    *shellSurface = Test::createXdgToplevelSurface(surface->get(), [minSize](Test::XdgToplevel *toplevel) {
        toplevel->set_min_size(minSize.width(), minSize.height());
    });
    QVERIFY(*shellSurface);

    *window = Test::renderAndWaitForShown(surface->get(), QSize(400, 300), Qt::blue);
    QVERIFY(*window);

    QTRY_VERIFY((*window)->tilingState().mode == TilingState::Mode::Tiled);
}

void TilingEmergeTest::createTiledWindowWithAppId(std::unique_ptr<KWayland::Client::Surface> *surface,
                                                  std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                                  Window **window, const QString &appId)
{
    *surface = Test::createSurface();
    QVERIFY(*surface);
    *shellSurface = Test::createXdgToplevelSurface(surface->get(), [appId](Test::XdgToplevel *toplevel) {
        toplevel->set_app_id(appId);
    });
    QVERIFY(*shellSurface);

    *window = Test::renderAndWaitForShown(surface->get(), QSize(400, 300), Qt::blue);
    QVERIFY(*window);

    QTRY_VERIFY((*window)->tilingState().mode == TilingState::Mode::Tiled);
}

EmergeLayoutEngine *TilingEmergeTest::emergeEngine()
{
    return qobject_cast<EmergeLayoutEngine *>(m_tileManager->layoutEngine(m_desktop));
}

static bool rectNear(const QRectF &got, qreal x, qreal y, qreal w, qreal h)
{
    return qAbs(got.x() - x) < 1.0 && qAbs(got.y() - y) < 1.0
        && qAbs(got.width() - w) < 1.0 && qAbs(got.height() - h) < 1.0;
}

static QString geomStr(const QRectF &g)
{
    return QStringLiteral("(%1, %2, %3 x %4)").arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height());
}

static void verifyView(EmergeLayoutEngine *engine, qreal expected, const char *context)
{
    QVERIFY2(engine, context);
    QVERIFY2(qAbs(engine->viewportOffset() - expected) < 1e-6,
             qPrintable(QStringLiteral("%1: view offset %2, want %3")
                            .arg(QString::fromLatin1(context))
                            .arg(engine->viewportOffset())
                            .arg(expected)));
}

static bool clipEquals(const Window *window, const RectF &rect)
{
    const std::optional<RectF> clip = window->clipRect();
    return clip.has_value() && *clip == rect;
}

static bool clipIsEmpty(const Window *window)
{
    const std::optional<RectF> clip = window->clipRect();
    return clip.has_value() && clip->isEmpty();
}

static RectF workArea(const LogicalOutput *output)
{
    return workspace()->clientArea(MaximizeArea, output);
}

static RectF insetArea(const RectF &area, const QMarginsF &margins)
{
    const qreal left = qMax(qreal(0.0), margins.left());
    const qreal top = qMax(qreal(0.0), margins.top());
    const qreal right = qMax(qreal(0.0), margins.right());
    const qreal bottom = qMax(qreal(0.0), margins.bottom());
    const RectF inset(area.x() + left, area.y() + top,
                      area.width() - left - right, area.height() - top - bottom);
    if (!inset.isValid() || inset.width() <= 1.0 || inset.height() <= 1.0) {
        return area;
    }
    return inset;
}

static void setFullScreenAndAck(Window *window, KWayland::Client::Surface *surface,
                                Test::XdgToplevel *shellSurface, bool fullScreen)
{
    QSignalSpy surfaceConfigureSpy(shellSurface->xdgSurface(), &Test::XdgSurface::configureRequested);
    QSignalSpy toplevelConfigureSpy(shellSurface, &Test::XdgToplevel::configureRequested);
    window->setFullScreen(fullScreen);
    for (int i = 0; i < 20 && window->isFullScreen() != fullScreen; ++i) {
        if (!surfaceConfigureSpy.wait(2000)) {
            break;
        }
        shellSurface->xdgSurface()->ack_configure(surfaceConfigureSpy.last().at(0).value<quint32>());
        const QSize sz = toplevelConfigureSpy.last().at(0).toSize();
        Test::render(surface, sz.isValid() ? sz : QSize(400, 300), Qt::blue);
        Test::flushWaylandConnection();
    }
}

static bool syncTiledWindowGeometry(Window *window, KWayland::Client::Surface *surface,
                                    Test::XdgToplevel *shellSurface)
{
    if (!window || !surface || !shellSurface) {
        return false;
    }
    QSignalSpy surfaceConfigureSpy(shellSurface->xdgSurface(), &Test::XdgSurface::configureRequested);
    QSignalSpy toplevelConfigureSpy(shellSurface, &Test::XdgToplevel::configureRequested);
    window->moveResize(window->moveResizeGeometry());
    for (int i = 0; i < 20 && window->frameGeometry() != window->moveResizeGeometry(); ++i) {
        if (!surfaceConfigureSpy.wait(2000)) {
            break;
        }
        shellSurface->xdgSurface()->ack_configure(surfaceConfigureSpy.last().at(0).value<quint32>());
        if (toplevelConfigureSpy.isEmpty()) {
            continue;
        }
        const QSize sz = toplevelConfigureSpy.last().at(0).toSize();
        Test::render(surface, sz.isValid() ? sz : QSize(400, 300), Qt::blue);
        Test::flushWaylandConnection();
        for (int spin = 0; spin < 20 && window->frameGeometry() != window->moveResizeGeometry(); ++spin) {
            QTest::qWait(5);
        }
    }
    return window->frameGeometry() == window->moveResizeGeometry();
}

void TilingEmergeTest::testEmergePolicyBalancesWidths()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);

    // One column under the Emerge policy fills the viewport.
    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    // Two columns split it evenly.
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    // A third leaves the first two at half width; the view scrolls to it.
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - 640) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    verifyView(engine, 0.5, "third column");
}

void TilingEmergeTest::testGapDoesNotLeaveVoid()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(16);
    root->setGapMargins(QMarginsF(16, 16, 16, 16));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    // The stack spans the full cross extent: the first tile starts at the outer
    // margin, the pair is separated by exactly gapBetween, and the last tile
    // ends at the opposite outer margin. Reserving the gaps a second time in
    // the distribution left a void at the bottom.
    const QRectF first = m_window->moveResizeGeometry();
    const QRectF second = m_window2->moveResizeGeometry();
    QVERIFY2(qAbs(first.top() - 16.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(second.top() - (first.bottom() + 16.0)) < 1.0,
             qPrintable(QStringLiteral("w1 %1 / w2 %2").arg(geomStr(first), geomStr(second))));
    QVERIFY2(qAbs(second.bottom() - (1024.0 - 16.0)) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(second))));
}

void TilingEmergeTest::testKweriPolicyKeepsColumnWidths()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    // Every column opens at the default half width, including the first.
    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    // The third opens at 0.5 too: the strip is 1.5 wide and scrolls.
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - 640) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    verifyView(engine, 0.5, "third column");
}

void TilingEmergeTest::testKweriMaximizeSingleColumn()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeMaximizeSingleColumn(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    // Opening a second column ends the lone-column case: both are half width.
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
}

void TilingEmergeTest::testPolicySwitchRedefaultsWidths()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);

    // A lone untouched Emerge column fills the view; switching to Kweri
    // re-defaults it, and switching back rebalances it to full width.
    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    engine->setEmergeColumnPolicy(1);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 (Kweri) geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    engine->setEmergeColumnPolicy(0);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w1 (Emerge) geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    // A width the user set must survive a policy switch.
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    engine->adjustColumnRatio(0.1); // active column 1: 0.6 of the output
    QVERIFY2(qAbs(m_window2->moveResizeGeometry().width() - 768) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    engine->setEmergeColumnPolicy(1);
    QVERIFY2(qAbs(m_window2->moveResizeGeometry().width() - 768) < 1.0,
             qPrintable(QStringLiteral("w2 (Kweri) geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    // The untouched first column did re-default to the half-width default.
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - 640) < 1.0,
             qPrintable(QStringLiteral("w1 (Kweri) geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
}

void TilingEmergeTest::testLazyScroll()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Third column active, view scrolled to it.
    verifyView(engine, 0.5, "created three");

    // A focus move to an already-visible column does not scroll.
    engine->focusColumn(1);
    verifyView(engine, 0.5, "focus middle");

    // Entering from the right pins the column to the left edge.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");

    // A column fully inside the view leaves the offset alone.
    engine->focusColumn(1);
    verifyView(engine, 0.0, "focus middle from left");

    // Entering from the left pins the column to the right edge.
    engine->focusColumn(2);
    verifyView(engine, 0.5, "focus last");
}

void TilingEmergeTest::testCenteredScroll()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Centre = strip position + extent / 2 - 0.5; the first and last columns
    // may centre past the strip ends (negative / past-tail offsets).
    engine->focusColumn(0);
    verifyView(engine, -0.25, "centred first");
    engine->focusColumn(1);
    verifyView(engine, 0.25, "centred middle");
    engine->focusColumn(2);
    verifyView(engine, 0.75, "centred last");
}

void TilingEmergeTest::testVerticalCenteredScroll()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeAxis(2);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // The same centring maths applies along the vertical main axis; a 0.5-tall
    // column centred at the head puts the window between y=256 and y=768.
    engine->focusColumn(0);
    verifyView(engine, -0.25, "vertical centred first");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 256, 1280, 512),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    engine->focusColumn(2);
    verifyView(engine, 0.75, "vertical centred last");
}

void TilingEmergeTest::testGroupedScroll()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(2);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Two half-width columns fit together, so focusing the middle one groups
    // it with its neighbour on the side nearer the viewport centre and centres
    // the pair: columns 1 and 2 span [0.5, 1.5], centred at offset 0.5.
    engine->focusColumn(1);
    verifyView(engine, 0.5, "grouped middle");
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
}

void TilingEmergeTest::testGroupedExcludesNonFittingNeighbours()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(2);
    // Three-quarter columns cannot share the view with a neighbour.
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // The group is just the focused column, centred at 0.75 + 0.375 - 0.5.
    engine->focusColumn(1);
    verifyView(engine, 0.625, "lone group");
}

void TilingEmergeTest::testOnOverflowFitsUsesLazy()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(3);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Two half-width columns fit, so OnOverflow behaves lazily: no scroll when
    // the column is already visible (Centered would report 0.25).
    engine->focusColumn(0);
    verifyView(engine, 0.0, "overflow first");
    engine->focusColumn(1);
    verifyView(engine, 0.0, "overflow middle");
}

void TilingEmergeTest::testOnOverflowDoesNotFitCenters()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(3);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    engine->focusColumn(0);
    verifyView(engine, 0.0, "overflow first");
    // 0.75 + 0.375 - 0.5 = 0.625 (lazy would leave the column at 0.75).
    engine->focusColumn(1);
    verifyView(engine, 0.625, "overflow middle");
}

void TilingEmergeTest::testCenterGridWhenFits()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeCenterGridWhenFits(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);

    // A 0.5-wide strip narrower than the view is centred: (0.5 - 1) / 2.
    verifyView(engine, -0.25, "centred grid");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 320, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
}

void TilingEmergeTest::testAlwaysCenterSingleColumn()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeDefaultColumnWidth(0.4);
    engine->setEmergeAlwaysCenterSingleColumn(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);

    // (0.4 - 1) / 2 = -0.3, with Lazy mode pinning would otherwise report 0.
    verifyView(engine, -0.3, "centred lone column");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 384, 0, 512, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
}

void TilingEmergeTest::testWidthChangeKeepsViewOffset()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);
    verifyView(engine, 0.5, "created three");

    // Shrinking the focused column keeps the relative offset because it is
    // still fully inside the view.
    engine->adjustColumnRatio(-0.1);
    verifyView(engine, 0.5, "narrowed");

    // Widening it past the trailing edge snaps the view just enough to fit it.
    engine->adjustColumnRatio(0.5);
    verifyView(engine, 0.9, "widened past the edge");
}

void TilingEmergeTest::testReturnToOnClose()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    // Three-quarter columns: opening B scrolls the view (B alone measures
    // 0.75, so revealing it at the right edge needs an offset of 0.5).
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    verifyView(engine, 0.0, "one column");

    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    verifyView(engine, 0.5, "two columns");

    // B opened immediately right of A and took focus; closing it returns the
    // focus and the pre-open view to A.
    workspace()->activateWindow(m_window2);
    QCOMPARE(engine->primaryWindow(), m_window2);

    QSignalSpy closedSpy(m_window2, &Window::closed);
    m_shellSurface2.reset();
    m_surface2.reset();
    QVERIFY(closedSpy.wait());
    m_window2 = nullptr;

    QTRY_COMPARE(engine->primaryWindow(), m_window);
    verifyView(engine, 0.0, "returned to opener");
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 960, 1024),
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
}

void TilingEmergeTest::testMinimumHeights()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);

    // Minimum heights above half the output: the weighted split cannot honour
    // them both, so the stack must overflow rather than shrink either window.
    createTiledWindowWithMinSize(&m_surface, &m_shellSurface, &m_window, QSize(200, 600));
    createTiledWindowWithMinSize(&m_surface2, &m_shellSurface2, &m_window2, QSize(200, 600));
    QVERIFY(m_window && m_window2);

    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    QTRY_VERIFY2(m_window->moveResizeGeometry().height() >= 599.0,
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QTRY_VERIFY2(m_window2->moveResizeGeometry().height() >= 599.0,
                 qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    // The minimum-size handling is policy independent.
    engine->setEmergeColumnPolicy(1);
    QTRY_VERIFY2(m_window->moveResizeGeometry().height() >= 599.0,
                 qPrintable(QStringLiteral("w1 (Kweri) geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QTRY_VERIFY2(m_window2->moveResizeGeometry().height() >= 599.0,
                 qPrintable(QStringLiteral("w2 (Kweri) geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
}

void TilingEmergeTest::testVerticalMinimumSizes()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeAxis(2);

    // A vertical strip stacks tiles across the horizontal cross axis, so the
    // window's minimum width (not its height) must bound the stack shares.
    createTiledWindowWithMinSize(&m_surface, &m_shellSurface, &m_window, QSize(600, 200));
    createTiledWindowWithMinSize(&m_surface2, &m_shellSurface2, &m_window2, QSize(600, 200));
    QVERIFY(m_window && m_window2);

    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    QTRY_VERIFY2(m_window->moveResizeGeometry().width() >= 599.0,
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QTRY_VERIFY2(m_window2->moveResizeGeometry().width() >= 599.0,
                 qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    // Under Kweri the column's main extent is bounded by the window's minimum
    // height, not its minimum width: the 600px width minimum must not stretch
    // the half-height column to 600px.
    engine->setEmergeColumnPolicy(1);
    QTRY_VERIFY2(qAbs(m_window->moveResizeGeometry().height() - 512.0) < 1.0,
                 qPrintable(QStringLiteral("w1 (Kweri) geometry %1")
                                .arg(geomStr(m_window->moveResizeGeometry()))));
}

void TilingEmergeTest::testTabbedByDefault()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeTabbedByDefault(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY(m_window && m_window2);

    // Joining the second window to the first column leaves that column tabbed:
    // only the active window is visible; the inactive one shares the column rect
    // and is clipped away.
    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    QTRY_VERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
                 qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "active tab is not clipped to the output");
    QVERIFY2(clipIsEmpty(m_window), "inactive tab is not clipped away");

    // Switching tabs reflows the same column without scrolling the strip.
    verifyView(engine, 0.0, "before tab switch");
    engine->focusWindow(m_window);
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QTRY_VERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
                 qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "new active tab is not clipped to the output");
    QVERIFY2(clipIsEmpty(m_window2), "new inactive tab is not clipped away");
    verifyView(engine, 0.0, "after tab switch");
}

void TilingEmergeTest::testTabbedInactiveClipEmpty()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeTabbedByDefault(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY(m_window && m_window2);
    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    QTRY_VERIFY2(clipIsEmpty(m_window), "inactive tab should have an empty clip");
    QTRY_VERIFY2(clipEquals(m_window2, m_output->geometryF()), "active tab should clip to the output");

    engine->focusWindow(m_window);
    QTRY_VERIFY2(clipEquals(m_window, m_output->geometryF()), "focused tab should clip to the output");
    QTRY_VERIFY2(clipIsEmpty(m_window2), "unfocused tab should have an empty clip");
}

void TilingEmergeTest::testContinuousStripClippedToOutput()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Third column active at offset 0.5: columns span -640..1920 continuously at
    // their true half width and every window is clipped to the output.
    verifyView(engine, 0.5, "three columns");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), -640, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, m_output->geometryF()), "window is not clipped to the output");
    }

    // Focusing the first column scrolls the strip the other way; the off-view
    // column keeps its true geometry rather than being clamped.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 1280, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, m_output->geometryF()), "window is not clipped to the output");
    }
}

void TilingEmergeTest::testOffscreenStackKeepsContinuousLayout()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    // One column holding a stack of two windows.
    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    // Two more columns scroll the stacked column fully off the left edge.
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);
    std::unique_ptr<KWayland::Client::Surface> surface4 = Test::createSurface();
    QVERIFY(surface4);
    std::unique_ptr<Test::XdgToplevel> shellSurface4 = Test::createXdgToplevelSurface(surface4.get());
    QVERIFY(shellSurface4);
    Window *window4 = Test::renderAndWaitForShown(surface4.get(), QSize(400, 300), Qt::blue);
    QVERIFY(window4);
    QTRY_VERIFY(window4->tilingState().mode == TilingState::Mode::Tiled);

    verifyView(engine, 0.5, "three columns with a stack");

    // Both off-view tiles stay at the stack column's true position and keep
    // their own cross shares; the output clip hides them.
    const QRectF first = m_window->moveResizeGeometry();
    const QRectF second = m_window2->moveResizeGeometry();
    QVERIFY2(rectNear(first, -640, 0, 640, 512),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(rectNear(second, -640, 512, 640, 512),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(second))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");
}

void TilingEmergeTest::testOffscreenColumnsClipToOutput()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Active third, first fully off the left edge with continuous geometry.
    verifyView(engine, 0.5, "three columns");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), -640, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "off-view w1 is not clipped to the output");

    // Scrolling back puts the third fully off the right edge.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 1280, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window3, m_output->geometryF()), "off-view w3 is not clipped to the output");
}

void TilingEmergeTest::testNoSidePeekIntoOuterGap()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(100, 0, 100, 0));

    const RectF layoutArea = insetArea(workArea(m_output), QMarginsF(100, 0, 100, 0));
    QVERIFY2(rectNear(layoutArea, 100, 0, 1080, 1024),
             qPrintable(QStringLiteral("layout area %1").arg(geomStr(layoutArea))));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // The off-view trailing column starts at the inset edge and may overhang
    // into the outer-gap band, but is clipped at the full output edge.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    const QRectF third = m_window3->moveResizeGeometry();
    QVERIFY2(rectNear(third, 1185, 0, 535, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.left() >= layoutArea.right() - 1.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.right() > layoutArea.right(),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(clipEquals(m_window3, m_output->geometryF()), "w3 is not clipped to the output");

    // The leading side mirrors it once the third column is focused.
    engine->focusColumn(2);
    verifyView(engine, 0.5, "focus third");
    const QRectF first = m_window->moveResizeGeometry();
    QVERIFY2(rectNear(first, -440, 0, 535, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(first.right() > 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
}

void TilingEmergeTest::testNoSidePeekVertical()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeAxis(2);
    engine->setEmergeColumnPolicy(1);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(0, 100, 0, 100));

    const RectF layoutArea = insetArea(workArea(m_output), QMarginsF(0, 100, 0, 100));
    QVERIFY2(rectNear(layoutArea, 0, 100, 1280, 824),
             qPrintable(QStringLiteral("layout area %1").arg(geomStr(layoutArea))));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Vertical strip: the trailing column starts at the inset edge and may
    // overhang into the outer-gap band, but is clipped at the full output edge.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    const QRectF third = m_window3->moveResizeGeometry();
    QVERIFY2(rectNear(third, 0, 929, 1280, 407),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.top() >= layoutArea.bottom() - 1.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.top() < 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(clipEquals(m_window3, m_output->geometryF()), "w3 is not clipped to the output");
    Tile *thirdTile = root->tileForWindow(m_window3);
    QVERIFY(thirdTile);
    QVERIFY2(thirdTile->relativeGeometry().y() >= 1.0 - 1e-6,
             qPrintable(QStringLiteral("tile y %1").arg(thirdTile->relativeGeometry().y())));

    // Focusing the third column mirrors the leading column at the top edge.
    engine->focusColumn(2);
    verifyView(engine, 0.5, "focus third");
    const QRectF first = m_window->moveResizeGeometry();
    QVERIFY2(rectNear(first, 0, -312, 1280, 407),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(first.bottom() > 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
}

void TilingEmergeTest::testFullWidthAppRuleLocksColumn()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindowWithAppId(&m_surface, &m_shellSurface, &m_window,
                               QStringLiteral("org.kde.kwe.full"));
    createTiledWindowWithAppId(&m_surface2, &m_shellSurface2, &m_window2,
                               QStringLiteral("org.kde.kwe.normal"));

    // Give A a manual width first: the rule must lock it even though the column
    // is already user-set (the old rule path skipped those).
    engine->focusColumn(0);
    engine->adjustColumnRatio(0.1);
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - 768.0) < 1.0,
             qPrintable(QStringLiteral("w1 (manual) geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    engine->setEmergeWindowWidthRules({{QStringLiteral("org.kde.kwe.full"), 1.0}});
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - 1280.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    // Active A fills the viewport; B is fully off-screen.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus full-width");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(m_window2->moveResizeGeometry().x() >= 1280.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    // Active B hides A completely; the barrier may push the view past
    // stripExtent - 1.
    engine->focusColumn(1);
    QVERIFY2(engine->viewportOffset() >= 1.0,
             qPrintable(QStringLiteral("view offset %1").arg(engine->viewportOffset())));
    const QRectF fullOffscreen = m_window->moveResizeGeometry();
    QVERIFY2(fullOffscreen.x() + fullOffscreen.width() <= 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(fullOffscreen))));
    QVERIFY2(m_window2->moveResizeGeometry().x() < 1280.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(m_window2->moveResizeGeometry().top() < 1024.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));

    // Width verbs cannot unlock it.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "refocus full-width");
    engine->adjustColumnRatio(-0.4);
    engine->switchPresetColumnWidth();
    engine->adjustTileSize(m_window, 0.1, Qt::Horizontal);
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    verifyView(engine, 0.0, "after width verbs");

    // Removing the rule unlocks the column and restores the Kweri default.
    engine->setEmergeWindowWidthRules({});
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - 640.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
}

void TilingEmergeTest::testFullWidthAppRuleClip()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeWindowWidthRules({{QStringLiteral("org.kde.kwe.full"), 1.0}});

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(100, 0, 100, 0));

    const RectF layoutArea = insetArea(workArea(m_output), QMarginsF(100, 0, 100, 0));
    QVERIFY2(rectNear(layoutArea, 100, 0, 1080, 1024),
             qPrintable(QStringLiteral("layout area %1").arg(geomStr(layoutArea))));

    createTiledWindowWithAppId(&m_surface, &m_shellSurface, &m_window,
                               QStringLiteral("org.kde.kwe.full"));
    createTiledWindowWithAppId(&m_surface2, &m_shellSurface2, &m_window2,
                               QStringLiteral("org.kde.kwe.normal"));

    // B active pushes the locked A off the left edge of the inset layout area;
    // A keeps its full width and may overhang into the left gap band, clipped
    // at the full output edge.
    engine->focusColumn(1);
    QVERIFY2(engine->viewportOffset() >= 1.0,
             qPrintable(QStringLiteral("view offset %1").arg(engine->viewportOffset())));
    const QRectF full = m_window->moveResizeGeometry();
    QVERIFY2(rectNear(full, -980, 0, 1075, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(full))));
    QVERIFY2(full.left() < layoutArea.left(),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(full))));
    QVERIFY2(full.right() > 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(full))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    Tile *fullTile = root->tileForWindow(m_window);
    QVERIFY(fullTile);
    QVERIFY2(qAbs(fullTile->relativeGeometry().width() * layoutArea.width() - layoutArea.width()) < 1.0,
             qPrintable(QStringLiteral("tile width %1").arg(fullTile->relativeGeometry().width() * layoutArea.width())));

    // B is the lone visible normal column, so it fills the inset tiled width;
    // its shared edge with A trims half the between-tile gap while its outer
    // edge trims 0, so the gap to the peeking A window is the full GapBetween.
    const QRectF normal = m_window2->moveResizeGeometry();
    QVERIFY2(rectNear(normal, 105, 0, 1075, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(normal))));
    QVERIFY2(qAbs((normal.left() - full.right()) - 10.0) < 1.0,
             qPrintable(QStringLiteral("shared gap %1 (w1 %2 / w2 %3)")
                            .arg(normal.left() - full.right())
                            .arg(geomStr(full), geomStr(normal))));
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");
}

void TilingEmergeTest::testLoneVisibleNormalFills()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeWindowWidthRules({{QStringLiteral("org.kde.kwe.full"), 1.0}});

    // The locked column stays on the continuous strip, clipped when off-view.
    createTiledWindowWithAppId(&m_surface, &m_shellSurface, &m_window,
                               QStringLiteral("org.kde.kwe.full"));
    createTiledWindowWithAppId(&m_surface2, &m_shellSurface2, &m_window2,
                               QStringLiteral("org.kde.kwe.normal"));

    engine->focusColumn(1);
    QVERIFY2(engine->viewportOffset() >= 1.0,
             qPrintable(QStringLiteral("view offset %1").arg(engine->viewportOffset())));

    // B is the only visible normal column while the locked A is hidden, so it
    // renders at the full tiled width. A stays continuously off the left edge
    // and is clipped out.
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    const QRectF offView = m_window->moveResizeGeometry();
    QVERIFY2(offView.x() + offView.width() <= 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(offView))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");

    // A second normal column ends the fill and restores the Kweri half widths.
    createTiledWindowWithAppId(&m_surface3, &m_shellSurface3, &m_window3,
                               QStringLiteral("org.kde.kwe.normal2"));
    const QRectF firstNormal = m_window2->moveResizeGeometry();
    const QRectF secondNormal = m_window3->moveResizeGeometry();
    QVERIFY2(rectNear(firstNormal, 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(firstNormal))));
    QVERIFY2(rectNear(secondNormal, 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(secondNormal))));
}

void TilingEmergeTest::testLoneVisibleNormalDoesNotFillBesideStraddlingFullWidth()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeWindowWidthRules({{QStringLiteral("org.kde.kwe.full"), 1.0}});

    // Order the strip as A(full), C(normal), B(full). Focusing C keeps A
    // hidden on the left while B straddles the right edge.
    createTiledWindowWithAppId(&m_surface, &m_shellSurface, &m_window,
                               QStringLiteral("org.kde.kwe.full"));
    createTiledWindowWithAppId(&m_surface2, &m_shellSurface2, &m_window2,
                               QStringLiteral("org.kde.kwe.normal"));
    createTiledWindowWithAppId(&m_surface3, &m_shellSurface3, &m_window3,
                               QStringLiteral("org.kde.kwe.full"));

    engine->focusColumn(1);
    verifyView(engine, 1.0, "normal between full-width columns");

    // A is off-view, but B is straddling, so C must keep its stored half width
    // instead of expanding to full width and overlapping B.
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 640, 0, 1280, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    QVERIFY2(qAbs(m_window2->moveResizeGeometry().right() - m_window3->moveResizeGeometry().left()) < 1.0,
             "normal column overlaps the straddling full-width column");

    // C's stored width is still resizable.
    engine->adjustColumnRatio(0.1);
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 768, 1024),
             qPrintable(QStringLiteral("w2 resized geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(qAbs(m_window2->moveResizeGeometry().right() - m_window3->moveResizeGeometry().left()) < 1.0,
             "normal column overlaps the full-width column after resize");

    // Once the remaining full-width column is fully off-view, the lone visible
    // normal column fills the viewport as intended.
    engine->removeWindow(m_window3);
    engine->focusColumn(1);
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w2 filled geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
}

void TilingEmergeTest::testEmergeHoverFocusFullyVisible()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    engine->focusColumn(0);
    verifyView(engine, -0.25, "centred first");
    QVERIFY2(syncTiledWindowGeometry(m_window, m_surface.get(), m_shellSurface.get()),
             "w1 frame geometry did not sync");
    QVERIFY2(syncTiledWindowGeometry(m_window2, m_surface2.get(), m_shellSurface2.get()),
             "w2 frame geometry did not sync");
    QVERIFY2(syncTiledWindowGeometry(m_window3, m_surface3.get(), m_shellSurface3.get()),
             "w3 frame geometry did not sync");

    // Default (off): hover focus is unrestricted.
    QVERIFY2(engine->allowsHoverFocus(m_window), "default hover focus rejected fully visible window");
    QVERIFY2(engine->allowsHoverFocus(m_window2), "default hover focus rejected straddler");
    QVERIFY2(engine->allowsHoverFocus(m_window3), "default hover focus rejected off-view window");
    QVERIFY2(controller->allowsHoverFocus(m_window2), "default controller hover focus rejected straddler");

    engine->setEmergeHoverFocusFullyVisible(true);
    QVERIFY2(engine->allowsHoverFocus(m_window), "fully visible window rejected");
    QVERIFY2(!engine->allowsHoverFocus(m_window2), "straddling window allowed hover focus");
    QVERIFY2(!engine->allowsHoverFocus(m_window3), "off-view window allowed hover focus");
    QVERIFY2(!controller->allowsHoverFocus(m_window2), "controller allowed straddler hover focus");
    QVERIFY2(engine->allowsHoverFocus(nullptr), "null window rejected");

    // A floating window is outside the strip and unaffected.
    workspace()->activateWindow(m_window3);
    QTRY_VERIFY2(workspace()->activeWindow() == m_window3, "w3 did not become active");
    controller->toggleFloating();
    QTRY_VERIFY2(m_window3->tilingState().mode == TilingState::Mode::Floating, "w3 did not float");
    QVERIFY2(engine->allowsHoverFocus(m_window3), "floating window rejected by Emerge engine");
    QVERIFY2(controller->allowsHoverFocus(m_window3), "floating window rejected by controller");
}

void TilingEmergeTest::testEmergeHoverFocusPointerGuard()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeHoverFocusFullyVisible(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    engine->focusColumn(0);
    verifyView(engine, -0.25, "centred first");
    QTRY_VERIFY2(workspace()->activeWindow() == m_window, "w1 did not become active");
    QVERIFY2(syncTiledWindowGeometry(m_window, m_surface.get(), m_shellSurface.get()),
             "w1 frame geometry did not sync");
    QVERIFY2(syncTiledWindowGeometry(m_window2, m_surface2.get(), m_shellSurface2.get()),
             "w2 frame geometry did not sync");
    QVERIFY2(syncTiledWindowGeometry(m_window3, m_surface3.get(), m_shellSurface3.get()),
             "w3 frame geometry did not sync");

    const Options::FocusPolicy oldPolicy = options->focusPolicy();
    const int oldDelayInterval = options->delayFocusInterval();
    auto optionsGuard = qScopeGuard([oldPolicy, oldDelayInterval]() {
        workspace()->cancelDelayFocus();
        options->setFocusPolicy(oldPolicy);
        options->setDelayFocusInterval(oldDelayInterval);
    });
    options->setFocusPolicy(Options::FocusFollowsMouse);
    options->setDelayFocusInterval(0);
    workspace()->cancelDelayFocus();

    // Hovering a straddling column must not schedule focus.
    m_window2->pointerEnterEvent(QPointF(1000, 500));
    QTest::qWait(50);
    QVERIFY2(workspace()->activeWindow() == m_window, "hover-focused a straddling column");

    // Click activation and keybind focus still work.
    workspace()->activateWindow(m_window2);
    QTRY_VERIFY2(workspace()->activeWindow() == m_window2, "click activation was blocked");
    engine->focusColumn(0);
    QTRY_VERIFY2(workspace()->activeWindow() == m_window, "keybind focus was blocked");

    // A pending delayed focus is dropped if the window slides out of full view.
    engine->setViewportOffset(0.0);
    verifyView(engine, 0.0, "two fully visible columns");
    QVERIFY2(engine->allowsHoverFocus(m_window2), "w2 should be fully visible at offset 0");
    options->setDelayFocusInterval(20);
    workspace()->cancelDelayFocus();
    workspace()->requestDelayFocus(m_window2);
    engine->setViewportOffset(-0.25);
    verifyView(engine, -0.25, "w2 straddles again");
    QVERIFY2(!engine->allowsHoverFocus(m_window2), "w2 should be straddling at -0.25");
    QTest::qWait(100);
    QVERIFY2(workspace()->activeWindow() == m_window, "delayed focus activated a straddling column");

    // Conversely, hovering a fully visible window focuses it.
    engine->setViewportOffset(0.0);
    verifyView(engine, 0.0, "w2 fully visible again");
    options->setDelayFocusInterval(0);
    workspace()->cancelDelayFocus();
    m_window2->pointerEnterEvent(QPointF(1000, 500));
    QTRY_VERIFY2(workspace()->activeWindow() == m_window2, "hover focus rejected a fully visible window");
}

void TilingEmergeTest::testStraddlerKeepsWidthAcrossFocusScroll()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);

    // Two 0.75-wide columns: the first straddles the left edge and keeps its
    // full 960 px width instead of being clamped or shrunk.
    verifyView(engine, 0.5, "two 0.75 columns");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), -640, 0, 960, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 320, 0, 960, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");

    // Focusing the first scrolls the strip back; the second now straddles the
    // right edge and still keeps its full width.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 960, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 960, 0, 960, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");
}

void TilingEmergeTest::testClipClearedOnMaximize()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");

    m_window->maximize(MaximizeFull);
    QTRY_VERIFY2(!m_window->clipRect().has_value(), "maximized window kept a clip");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 lost its clip");
}

void TilingEmergeTest::testClipClearedOnFloatAndRemove()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);
    QVERIFY2(clipEquals(m_window3, m_output->geometryF()), "w3 is not clipped to the output");

    // Floating the active tiled window removes it from the strip.
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    workspace()->activateWindow(m_window3);
    QTRY_VERIFY2(workspace()->activeWindow() == m_window3, "w3 did not become active");
    controller->toggleFloating();
    QTRY_VERIFY2(m_window3->tilingState().mode == TilingState::Mode::Floating,
                 "w3 did not float");
    QVERIFY2(!m_window3->clipRect().has_value(), "floated window kept a clip");

    // Removing a window directly from the engine also clears its clip.
    engine->removeWindow(m_window);
    QVERIFY2(!m_window->clipRect().has_value(), "removed window kept a clip");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "remaining window lost its clip");
}

void TilingEmergeTest::testClipClearedOnLayoutSwitch()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "w1 is not clipped to the output");
    QVERIFY2(clipEquals(m_window2, m_output->geometryF()), "w2 is not clipped to the output");

    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::MasterStack);
    QVERIFY2(!m_window->clipRect().has_value(), "w1 kept its Emerge clip after a layout switch");
    QVERIFY2(!m_window2->clipRect().has_value(), "w2 kept its Emerge clip after a layout switch");
}

void TilingEmergeTest::testFullscreenClearsClip()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "tiled window is not clipped to the output");

    setFullScreenAndAck(m_window, m_surface.get(), m_shellSurface.get(), true);
    QTRY_VERIFY2(m_window->isFullScreen(), "window did not enter fullscreen");
    QVERIFY2(!m_window->clipRect().has_value(), "fullscreen window kept a clip");

    setFullScreenAndAck(m_window, m_surface.get(), m_shellSurface.get(), false);
    QTRY_VERIFY2(!m_window->isFullScreen(), "window did not leave fullscreen");
    QVERIFY2(clipEquals(m_window, m_output->geometryF()), "window did not regain its output clip");
}

void TilingEmergeTest::testScrollMoveKeepsClipUnchanged()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);
    const RectF outputClip = m_output->geometryF();
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, outputClip), "window is not clipped to the output");
    }

    engine->setViewportOffset(0.25);
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 960, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, outputClip), "scroll changed the window clip");
    }

    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, outputClip), "focus scroll changed the window clip");
    }
}

void TilingEmergeTest::testStrutRespectsWorkAreaAndClipsStraddlers()
{
    const RectF fullOutput = m_output->geometryF();

    // A left-docked layer-shell panel reserves an 80 px strut.
    std::unique_ptr<KWayland::Client::Surface> panelSurface = Test::createSurface();
    QVERIFY(panelSurface);
    std::unique_ptr<Test::LayerSurfaceV1> panelShellSurface = Test::createLayerSurfaceV1(panelSurface.get(), QStringLiteral("panel"));
    QVERIFY(panelShellSurface);
    panelShellSurface->set_anchor(Test::LayerSurfaceV1::anchor_left);
    panelShellSurface->set_size(80, 1024);
    panelShellSurface->set_exclusive_zone(80);
    panelSurface->commit(KWayland::Client::Surface::CommitFlag::None);

    QSignalSpy panelConfigureSpy(panelShellSurface.get(), &Test::LayerSurfaceV1::configureRequested);
    QVERIFY(panelConfigureSpy.wait());
    panelShellSurface->ack_configure(panelConfigureSpy.last().at(0).toUInt());
    Window *panelWindow = Test::renderAndWaitForShown(panelSurface.get(), panelConfigureSpy.last().at(1).toSize(), Qt::red);
    QVERIFY(panelWindow);

    QTRY_VERIFY2(!(workspace()->clientArea(MaximizeArea, m_output) == fullOutput),
                 "panel strut did not shrink the work area");
    const RectF workAreaRect = workArea(m_output);
    QVERIFY2(rectNear(workAreaRect, 80, 0, 1200, 1024),
             qPrintable(QStringLiteral("work area %1").arg(geomStr(workAreaRect))));

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    QVERIFY2(clipEquals(m_window, fullOutput), "newly created window is not clipped to the output edge");
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    QVERIFY2(clipEquals(m_window2, fullOutput), "newly created window is not clipped to the output edge");
    QVERIFY(m_window && m_window2);

    QVERIFY2(!(workAreaRect == fullOutput), "work area unexpectedly equals the full output");
    // Layout/sizing respects the strut, but the render clip is the full output
    // so a cut column may use the strut strip up to the screen edge.
    for (Window *window : {m_window, m_window2}) {
        QVERIFY2(clipEquals(window, fullOutput), "window is not clipped to the full output geometry");
    }

    // Centred scroll puts the first half-width column across the left work-area
    // boundary while the focused second column lies inside the work area. The
    // straddler keeps its true width computed from the work area and hangs off
    // the work-area and output edges, clipped only at the output boundary.
    verifyView(engine, 0.25, "centred strut strip");
    const qreal columnWidth = workAreaRect.width() * 0.5;
    const qreal firstX = workAreaRect.x() - 0.25 * workAreaRect.width();
    const qreal secondX = workAreaRect.x() + 0.25 * workAreaRect.width();
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), firstX, workAreaRect.y(), columnWidth, workAreaRect.height()),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), secondX, workAreaRect.y(), columnWidth, workAreaRect.height()),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(qAbs(m_window->moveResizeGeometry().width() - columnWidth) < 1.0,
             "straddling column was resized to fit the work area");
    QVERIFY2(m_window->moveResizeGeometry().left() < workAreaRect.left(),
             "window geometry was clamped to the work area");
    QVERIFY2(m_window->moveResizeGeometry().left() < fullOutput.left(),
             "window geometry was clamped to the output edge");
    const QRectF focused = m_window2->moveResizeGeometry();
    QVERIFY2(focused.left() >= workAreaRect.left() && focused.right() <= workAreaRect.right()
                 && focused.top() >= workAreaRect.top() && focused.bottom() <= workAreaRect.bottom(),
             qPrintable(QStringLiteral("focused column %1 overlaps the strut or leaves the work area %2")
                            .arg(geomStr(focused), geomStr(workAreaRect))));

    // Removing the panel restores the full work area and reflows geometry/width
    // to it; the clip stays locked to the full output.
    panelShellSurface.reset();
    QVERIFY(Test::waitForWindowClosed(panelWindow));
    QTRY_VERIFY2(workspace()->clientArea(MaximizeArea, m_output) == fullOutput,
                 "work area did not return to the full output after removing the strut");
    const RectF restoredArea = workArea(m_output);
    const qreal restoredWidth = restoredArea.width() * 0.5;
    const qreal restoredFirstX = restoredArea.x() - 0.25 * restoredArea.width();
    const qreal restoredSecondX = restoredArea.x() + 0.25 * restoredArea.width();
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), restoredFirstX, restoredArea.y(), restoredWidth, restoredArea.height()),
                 qPrintable(QStringLiteral("w1 restored geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QTRY_VERIFY2(rectNear(m_window2->moveResizeGeometry(), restoredSecondX, restoredArea.y(), restoredWidth, restoredArea.height()),
                 qPrintable(QStringLiteral("w2 restored geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(clipEquals(m_window, fullOutput), "w1 clip changed after removing the strut");
    QVERIFY2(clipEquals(m_window2, fullOutput), "w2 clip changed after removing the strut");
}

void TilingEmergeTest::testOuterGapsInsetScrollingViewport()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(390, 10, 390, 10));

    const RectF layoutArea = insetArea(workArea(m_output), QMarginsF(390, 10, 390, 10));
    QVERIFY2(rectNear(layoutArea, 390, 10, 500, 1004),
             qPrintable(QStringLiteral("inset layout area %1").arg(geomStr(layoutArea))));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Centred scroll: the active last column stays inside the inset layout area
    // (respecting GapRight), and the middle half-width column straddles the left
    // inset edge and keeps its true width into the outer-gap band.
    verifyView(engine, 0.75, "centred three columns in inset");
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 520, 10, 245, 1004),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
    QVERIFY2(layoutArea.contains(m_window3->moveResizeGeometry()),
             qPrintable(QStringLiteral("focused w3 %1 leaves layout area %2")
                            .arg(geomStr(m_window3->moveResizeGeometry()), geomStr(layoutArea))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 270, 10, 240, 1004),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(qAbs((m_window2->moveResizeGeometry().width() + 10.0) - layoutArea.width() * 0.5) < 1.0,
             "straddling column lost its true half-width");
    QVERIFY2(m_window2->moveResizeGeometry().left() < layoutArea.left()
                 && m_window2->moveResizeGeometry().right() > layoutArea.left(),
             "straddling column does not overhang into the left gap band");
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, m_output->geometryF()), "window is not clipped to the full output");
    }

    // Scrolling focus to the first column moves the viewport; the focused column
    // lands inside the inset and the next column hangs off the right edge.
    engine->focusColumn(0);
    verifyView(engine, -0.25, "centred first column in inset");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 515, 10, 245, 1004),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(layoutArea.contains(m_window->moveResizeGeometry()),
             qPrintable(QStringLiteral("focused w1 %1 leaves layout area %2")
                            .arg(geomStr(m_window->moveResizeGeometry()), geomStr(layoutArea))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 770, 10, 240, 1004),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(m_window2->moveResizeGeometry().left() < layoutArea.right()
                 && m_window2->moveResizeGeometry().right() > layoutArea.right(),
             "straddling column does not overhang into the right gap band");

    // Gap Toggle presets: changing gapMargins reflows through gapMarginsChanged
    // and keeps the same relative focus/scroll state with no stale geometry.
    root->setGapMargins(QMarginsF(15, 10, 15, 10));
    verifyView(engine, -0.25, "gap toggle 15 keeps view");
    const RectF area15 = insetArea(workArea(m_output), QMarginsF(15, 10, 15, 10));
    QVERIFY2(rectNear(area15, 15, 10, 1250, 1004),
             qPrintable(QStringLiteral("gap-15 layout area %1").arg(geomStr(area15))));
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 328, 10, 620, 1004),
                 qPrintable(QStringLiteral("w1 gap-15 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(area15.contains(m_window->moveResizeGeometry()), "focused w1 leaves the gap-15 layout area");

    root->setGapMargins(QMarginsF(450, 10, 450, 10));
    verifyView(engine, -0.25, "gap toggle 450 keeps view");
    const RectF area450 = insetArea(workArea(m_output), QMarginsF(450, 10, 450, 10));
    QVERIFY2(rectNear(area450, 450, 10, 380, 1004),
             qPrintable(QStringLiteral("gap-450 layout area %1").arg(geomStr(area450))));
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 545, 10, 185, 1004),
                 qPrintable(QStringLiteral("w1 gap-450 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(area450.contains(m_window->moveResizeGeometry()), "focused w1 leaves the gap-450 layout area");

    root->setGapMargins(QMarginsF(15, 10, 15, 10));
    verifyView(engine, -0.25, "gap toggle back keeps view");
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 328, 10, 620, 1004),
                 qPrintable(QStringLiteral("w1 gap-15 restored geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(clipEquals(window, m_output->geometryF()), "gap toggle changed the full-output clip");
    }
}

void TilingEmergeTest::testSecondOutputNoBleed()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    // Keep the strip on the leading output throughout this case.
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *secondOutput = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            secondOutput = output;
            break;
        }
    }
    QVERIFY(secondOutput);
    const RectF secondGeometry = secondOutput->geometryF();
    QVERIFY2(secondGeometry.x() >= 1280.0,
             qPrintable(QStringLiteral("second output at %1").arg(secondGeometry.x())));

    // Re-resolve the first output's manager: the output configuration round-trip
    // is allowed to recreate output objects.
    m_output = workspace()->activeOutput();
    QVERIFY(m_output);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Centring the first column puts column 1 straddling the right edge and
    // column 2 fully past it in continuous strip coordinates.
    engine->focusColumn(0);
    verifyView(engine, -0.25, "centred first");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 320, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 960, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 1600, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));

    // Every window is clipped to the first output's full geometry, so the
    // continuous strip cannot draw onto the second output, and stays pinned
    // to the first output even when its geometry lies over the second.
    const RectF firstGeometry = m_output->geometryF();
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(window->output() == m_output, "window output flipped to the second output");
        QVERIFY2(clipEquals(window, firstGeometry), "window is not clipped to the first output");
        const std::optional<RectF> clip = window->clipRect();
        QVERIFY2(clip && !clip->intersects(secondGeometry), "window clip intersects the second output");
    }

    engine->focusColumn(2);
    verifyView(engine, 0.75, "centred last");
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(window->output() == m_output, "window output flipped after scrolling");
        QVERIFY2(clipEquals(window, firstGeometry), "window clip changed after scrolling");
    }
}

void TilingEmergeTest::testSecondOutputStripClipped()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *secondOutput = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            secondOutput = output;
            break;
        }
    }
    QVERIFY(secondOutput);
    const RectF secondGeometry = secondOutput->geometryF();

    m_output = workspace()->activeOutput();
    QVERIFY(m_output);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // The continuous strip runs past the first output edge; every window is
    // still clipped to the first output's full geometry, so nothing draws on
    // the second output.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 640, 0, 640, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(rectNear(m_window3->moveResizeGeometry(), 1280, 0, 640, 1024),
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));

    const RectF firstGeometry = m_output->geometryF();
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(window->output() == m_output, "window output flipped to the second output");
        QVERIFY2(clipEquals(window, firstGeometry), "window is not clipped to the first output");
        const std::optional<RectF> clip = window->clipRect();
        QVERIFY2(clip && !clip->intersects(secondGeometry), "window clip intersects the second output");
    }

    engine->focusColumn(2);
    verifyView(engine, 0.5, "focus last");
    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(window->output() == m_output, "window output flipped after scrolling");
        QVERIFY2(clipEquals(window, firstGeometry), "window clip changed after scrolling");
    }
}

void TilingEmergeTest::testSecondOutputSpawnJoinsFocusedStrip()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *secondOutput = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            secondOutput = output;
            break;
        }
    }
    QVERIFY(secondOutput);

    m_output = workspace()->activeOutput();
    QVERIFY(m_output);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(100, 0, 100, 0));
    const RectF layoutArea = insetArea(workArea(m_output), QMarginsF(100, 0, 100, 0));
    QVERIFY2(rectNear(layoutArea, 100, 0, 1080, 1024),
             qPrintable(QStringLiteral("layout area %1").arg(geomStr(layoutArea))));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Rightmost column focused on output 1 (centred half-width columns).
    engine->focusColumn(2);
    verifyView(engine, 0.75, "rightmost focused");
    QTRY_VERIFY2(workspace()->activeWindow() == m_window3, "w3 did not become active");
    const QRectF before = m_window3->moveResizeGeometry();
    QVERIFY2(rectNear(before, 375, 0, 535, 1024),
             qPrintable(QStringLiteral("w3 before spawn %1").arg(geomStr(before))));
    QVERIFY2(layoutArea.contains(before), "focused w3 is outside the inset layout area");

    // Simulate active-output drift to the neighbour: the new window must still
    // join the focused strip on output 1 instead of spawning on output 2.
    workspace()->setActiveOutput(secondOutput);
    QCOMPARE(workspace()->activeOutput(), secondOutput);

    createTiledWindow(&m_surface4, &m_shellSurface4, &m_window4);

    QVERIFY2(engine->windows().contains(m_window4), "new window did not join the output-1 strip");
    QVERIFY2(m_tileManager->rootTile(m_desktop)->tileForWindow(m_window4),
             "new window is not managed by output 1's tile manager");
    verifyView(engine, 1.25, "new column focused");
    QTRY_VERIFY2(workspace()->activeWindow() == m_window4
                     && workspace()->activeOutput() == m_output,
                 "new window did not become active on output 1");

    const QRectF added = m_window4->moveResizeGeometry();
    QVERIFY2(rectNear(added, 375, 0, 535, 1024),
             qPrintable(QStringLiteral("w4 geometry %1").arg(geomStr(added))));
    QVERIFY2(layoutArea.contains(added), "new window is outside the inset layout area");
    const QRectF shifted = m_window3->moveResizeGeometry();
    QVERIFY2(rectNear(shifted, -175, 0, 530, 1024),
             qPrintable(QStringLiteral("w3 after spawn %1").arg(geomStr(shifted))));
    QVERIFY2(shifted.left() < before.left() - 1.0, "strip did not scroll left on spawn");

    const RectF firstGeometry = m_output->geometryF();
    for (Window *window : {m_window, m_window2, m_window3, m_window4}) {
        QVERIFY2(window->output() == m_output, "window drifted off the first output");
        QVERIFY2(clipEquals(window, firstGeometry), "window is not clipped to the first output");
    }
}

} // namespace KWin

WAYLANDTEST_MAIN(KWin::TilingEmergeTest)
#include "tiling_emerge_test.moc"
