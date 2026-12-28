/*
    KWin - the KDE window manager
    SPDX-FileCopyrightText: 2026 KWin Tiling Fork

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "kwin_wayland_test.h"

#include "core/output.h"
#include "pointer_input.h"
#include "scene/scene.h"
#include "scene/windowitem.h"
#include "scene/workspacescene.h"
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
    void testSideParking();
    void testSideParkingPreservesStack();
    void testSideParkingDisablesPeek();
    void testSidePeekIntoOuterGap();
    void testSidePeekVertical();
    void testFullWidthAppRuleLocksColumn();
    void testFullWidthAppRuleSidePeek();
    void testLoneVisibleNormalFills();
    void testStraddlerKeepsWidthOnFocus();
    void testVerticalStraddlerKeepsHeight();
    // Keep the multi-output cases last: the second output persists for the rest
    // of the process once configured.
    void testSecondOutputNoBleed();
    void testSideParkingFallsBackOnSecondOutput();
    void testSecondOutputDiagonalAllowsOverhang();
    void testStraddlerOutputIdentity();
    void testStraddlerReaddsOnTiledOutput();
    void testStraddlerSendToOutput();
    void testConfinedWindowScanoutPredicate();

private:
    void createTiledWindow(std::unique_ptr<KWayland::Client::Surface> *surface,
                           std::unique_ptr<Test::XdgToplevel> *shellSurface,
                           Window **window);
    void createTiledWindowWithMinSize(std::unique_ptr<KWayland::Client::Surface> *surface,
                                      std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                      Window **window, const QSize &minSize);
    void createTiledWindowWithSize(std::unique_ptr<KWayland::Client::Surface> *surface,
                                   std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                   Window **window, const QSize &size);
    void createTiledWindowWithAppId(std::unique_ptr<KWayland::Client::Surface> *surface,
                                    std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                    Window **window, const QString &appId);
    EmergeLayoutEngine *emergeEngine();

    std::unique_ptr<KWayland::Client::Surface> m_surface;
    std::unique_ptr<KWayland::Client::Surface> m_surface2;
    std::unique_ptr<KWayland::Client::Surface> m_surface3;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface2;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface3;
    Window *m_window = nullptr;
    Window *m_window2 = nullptr;
    Window *m_window3 = nullptr;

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
    QVERIFY(Test::setupWaylandConnection());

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
    // Compiled-in default is true; these tests opt out for deterministic parking.
    engine->setEmergeParkSideways(false);
    engine->setEmergePeek(false);
    engine->setEmergePeekHeightPx(48);
    engine->setEmergeSidePeek(true);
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
    m_shellSurface.reset();
    m_shellSurface2.reset();
    m_shellSurface3.reset();
    m_window = nullptr;
    m_window2 = nullptr;
    m_window3 = nullptr;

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

void TilingEmergeTest::createTiledWindowWithSize(std::unique_ptr<KWayland::Client::Surface> *surface,
                                                 std::unique_ptr<Test::XdgToplevel> *shellSurface,
                                                 Window **window, const QSize &size)
{
    *surface = Test::createSurface();
    QVERIFY(*surface);
    *shellSurface = Test::createXdgToplevelSurface(surface->get());
    QVERIFY(*shellSurface);

    *window = Test::renderAndWaitForShown(surface->get(), size, Qt::blue);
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

// Helper: ack pending xdg configures until the window reaches the requested
// maximize state. xdg-shell applies state asynchronously on ack, and tiling
// may interleave extra configures, so we drain them in a bounded loop.
static void ackUntilMaximize(Window *window, KWayland::Client::Surface *surface,
                             Test::XdgToplevel *shellSurface, MaximizeMode target)
{
    QSignalSpy surfaceConfigureSpy(shellSurface->xdgSurface(), &Test::XdgSurface::configureRequested);
    QSignalSpy toplevelConfigureSpy(shellSurface, &Test::XdgToplevel::configureRequested);
    for (int i = 0; i < 20 && window->maximizeMode() != target; ++i) {
        if (!surfaceConfigureSpy.wait(2000)) {
            break;
        }
        shellSurface->xdgSurface()->ack_configure(surfaceConfigureSpy.last().at(0).value<quint32>());
        const QSize sz = toplevelConfigureSpy.last().at(0).toSize();
        Test::render(surface, sz.isValid() ? sz : QSize(400, 300), Qt::blue);
        Test::flushWaylandConnection();
    }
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

    // Joining the second window to the first column leaves that column tabbed,
    // so only the active window is on screen and the other is parked below
    // every output.
    QVERIFY(engine->insertWindow(m_window2, m_window, LayoutEngine::DropZone::InsertBelow));

    QTRY_VERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 640, 1024),
                 qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QTRY_VERIFY2(m_window->moveResizeGeometry().top() >= 1024.0,
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

    // Switching tabs reflows the same column without scrolling the strip.
    verifyView(engine, 0.0, "before tab switch");
    engine->focusWindow(m_window);
    QTRY_VERIFY2(rectNear(m_window->moveResizeGeometry(), 0, 0, 640, 1024),
                 qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    QTRY_VERIFY2(m_window2->moveResizeGeometry().top() >= 1024.0,
                 qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    verifyView(engine, 0.0, "after tab switch");
}

void TilingEmergeTest::testSideParking()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Third column active at offset 0.5: the first is fully off the left edge
    // and parks there, keeping its width and full cross layout (not below the
    // output).
    verifyView(engine, 0.5, "three columns");
    const QRectF first = m_window->moveResizeGeometry();
    QVERIFY2(first.x() + first.width() <= 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(first.width() - 640) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(first.top() < 1024.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));

    // Focusing the first column hides the third past the right edge.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    const QRectF third = m_window3->moveResizeGeometry();
    QVERIFY2(third.x() >= 1280.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.top() < 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
}

void TilingEmergeTest::testSideParkingPreservesStack()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);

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

    // Both off-view tiles share the main park position and keep their own
    // cross shares, so the column arrives sideways as a stack.
    const QRectF first = m_window->moveResizeGeometry();
    const QRectF second = m_window2->moveResizeGeometry();
    QVERIFY2(first.x() + first.width() <= 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(first.x() - second.x()) < 1.0,
             qPrintable(QStringLiteral("w1 %1 / w2 %2").arg(geomStr(first), geomStr(second))));
    QVERIFY2(qAbs(first.y() - second.y()) > 1.0,
             qPrintable(QStringLiteral("w1 %1 / w2 %2").arg(geomStr(first), geomStr(second))));
    QVERIFY2(qAbs(first.height() - 512.0) < 1.0 && qAbs(second.height() - 512.0) < 1.0,
             qPrintable(QStringLiteral("w1 %1 / w2 %2").arg(geomStr(first), geomStr(second))));
}

void TilingEmergeTest::testSideParkingDisablesPeek()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);
    engine->setEmergePeek(true);
    engine->setEmergePeekHeightPx(48);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Side parking takes precedence over the peek band: the first column goes
    // off the left edge instead of into the bottom band.
    verifyView(engine, 0.5, "three columns");
    const QRectF first = m_window->moveResizeGeometry();
    QVERIFY2(first.x() + first.width() <= 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(first.top() < 1024.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));

    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    const QRectF third = m_window3->moveResizeGeometry();
    QVERIFY2(third.x() >= 1280.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.top() < 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
}

void TilingEmergeTest::testSidePeekIntoOuterGap()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);
    engine->setEmergeSidePeek(true);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(100, 0, 100, 0));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Third column off-view with the view on the first column: the trailing
    // column peeks (outer gap - GapBetween) into the right outer gap, leaving
    // the full between-tile gap to the on-screen window.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    const QRectF third = m_window3->moveResizeGeometry();
    QVERIFY2(qAbs(third.x() - 1190.0) < 1.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.x() < 1280.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.top() < 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    const QRectF rightNeighbour = m_window2->moveResizeGeometry();
    QVERIFY2(qAbs(rightNeighbour.x() + rightNeighbour.width() - 1180.0) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(rightNeighbour))));
    QVERIFY2(qAbs(third.x() - (rightNeighbour.x() + rightNeighbour.width()) - 10.0) < 1.0,
             qPrintable(QStringLiteral("w2 %1 / w3 %2").arg(geomStr(rightNeighbour), geomStr(third))));

    // The column body itself keeps its 640 px extent; only the window content
    // trims the off-screen outer margin.
    Tile *thirdTile = root->tileForWindow(m_window3);
    QVERIFY(thirdTile);
    QVERIFY2(qAbs(thirdTile->relativeGeometry().width() * 1280.0 - 640.0) < 1.0,
             qPrintable(QStringLiteral("tile width %1").arg(thirdTile->relativeGeometry().width() * 1280.0)));

    // With side peek off the column is fully hidden again.
    engine->setEmergeSidePeek(false);
    QVERIFY2(m_window3->moveResizeGeometry().x() >= 1280.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));

    // The leading side mirrors it once the third column is focused.
    engine->setEmergeSidePeek(true);
    engine->focusColumn(2);
    verifyView(engine, 0.5, "focus third");
    const QRectF first = m_window->moveResizeGeometry();
    const QRectF leftNeighbour = m_window2->moveResizeGeometry();
    QVERIFY2(qAbs(first.x() + first.width() - 90.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(leftNeighbour.x() - (first.x() + first.width()) - 10.0) < 1.0,
             qPrintable(QStringLiteral("w1 %1 / w2 %2").arg(geomStr(first), geomStr(leftNeighbour))));
}

void TilingEmergeTest::testSidePeekVertical()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeAxis(2);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);
    engine->setEmergeSidePeek(true);

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(0, 100, 0, 100));

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Vertical strip: the trailing column peeks (outer gap - GapBetween) into
    // the bottom outer gap, leaving the full between-tile gap above it.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    const QRectF third = m_window3->moveResizeGeometry();
    QVERIFY2(qAbs(third.y() - (1024.0 - 100.0 + 10.0)) < 1.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    QVERIFY2(third.y() < 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(third))));
    const QRectF lowerNeighbour = m_window2->moveResizeGeometry();
    QVERIFY2(qAbs(third.y() - (lowerNeighbour.y() + lowerNeighbour.height()) - 10.0) < 1.0,
             qPrintable(QStringLiteral("w2 %1 / w3 %2").arg(geomStr(lowerNeighbour), geomStr(third))));

    engine->setEmergeSidePeek(false);
    QVERIFY2(m_window3->moveResizeGeometry().y() >= 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));
}

void TilingEmergeTest::testFullWidthAppRuleLocksColumn()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);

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

void TilingEmergeTest::testFullWidthAppRuleSidePeek()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeParkSideways(true);
    engine->setEmergeSidePeek(true);
    engine->setEmergeWindowWidthRules({{QStringLiteral("org.kde.kwe.full"), 1.0}});

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    root->setGapBetween(10);
    root->setGapMargins(QMarginsF(100, 0, 100, 0));

    createTiledWindowWithAppId(&m_surface, &m_shellSurface, &m_window,
                               QStringLiteral("org.kde.kwe.full"));
    createTiledWindowWithAppId(&m_surface2, &m_shellSurface2, &m_window2,
                               QStringLiteral("org.kde.kwe.normal"));

    // B active pushes the locked A off the left edge. Like any other column A
    // may show the outer-gap side-peek sliver (100 px outer gap minus the 10 px
    // inner gap), but it stays outside the tiled area.
    engine->focusColumn(1);
    QVERIFY2(engine->viewportOffset() >= 1.0,
             qPrintable(QStringLiteral("view offset %1").arg(engine->viewportOffset())));
    const QRectF full = m_window->moveResizeGeometry();
    QVERIFY2(full.x() < 0.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(full))));
    QVERIFY2(qAbs(full.x() + full.width() - 90.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(full))));
    QVERIFY2(full.top() < 1024.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(full))));

    // B is the lone visible normal column, so it fills the tiled width; the
    // outer margins still inset its window to 100..1180.
    const QRectF normal = m_window2->moveResizeGeometry();
    QVERIFY2(qAbs(normal.x() - 100.0) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(normal))));
    QVERIFY2(qAbs(normal.x() + normal.width() - 1180.0) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(normal))));
    QVERIFY2(qAbs(normal.x() - (full.x() + full.width()) - 10.0) < 1.0,
             qPrintable(QStringLiteral("w1 %1 / w2 %2").arg(geomStr(full), geomStr(normal))));
}

void TilingEmergeTest::testLoneVisibleNormalFills()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeWindowWidthRules({{QStringLiteral("org.kde.kwe.full"), 1.0}});

    // Side parking stays off: below-union parking must not interfere.
    createTiledWindowWithAppId(&m_surface, &m_shellSurface, &m_window,
                               QStringLiteral("org.kde.kwe.full"));
    createTiledWindowWithAppId(&m_surface2, &m_shellSurface2, &m_window2,
                               QStringLiteral("org.kde.kwe.normal"));

    engine->focusColumn(1);
    QVERIFY2(engine->viewportOffset() >= 1.0,
             qPrintable(QStringLiteral("view offset %1").arg(engine->viewportOffset())));

    // B is the only visible normal column while the locked A is hidden, so it
    // renders at the full tiled width.
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 0, 0, 1280, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY2(m_window->moveResizeGeometry().top() >= 1024.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));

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

void TilingEmergeTest::testStraddlerKeepsWidthOnFocus()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);

    // Centring the new second column scrolls the view so the first becomes a
    // leading straddler; it keeps its full 960 px extent and runs off the edge.
    verifyView(engine, 0.625, "centred second");
    const QRectF first = m_window->moveResizeGeometry();
    QVERIFY2(qAbs(first.x() + 800.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(first.width() - 960.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(first.x() + first.width() - 160.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));

    // Cross-check the leaf: the tile keeps its true position and extent.
    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    Tile *firstTile = root->tileForWindow(m_window);
    QVERIFY(firstTile);
    QVERIFY2(qAbs(firstTile->relativeGeometry().x() + 0.625) < 1e-6,
             qPrintable(QStringLiteral("w1 tile x %1").arg(firstTile->relativeGeometry().x())));
    QVERIFY2(qAbs(firstTile->relativeGeometry().width() - 0.75) < 1e-6,
             qPrintable(QStringLiteral("w1 tile width %1").arg(firstTile->relativeGeometry().width())));

    // Focusing the first centres it; the second becomes a trailing straddler
    // and keeps its full width too.
    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first");
    const QRectF second = m_window2->moveResizeGeometry();
    QVERIFY2(qAbs(second.x() - 1120.0) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(second))));
    QVERIFY2(qAbs(second.width() - 960.0) < 1.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(second))));
    QVERIFY2(second.x() + second.width() > 1280.0,
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(second))));
}

void TilingEmergeTest::testVerticalStraddlerKeepsHeight()
{
    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeAxis(2);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);

    // On a vertical strip the previous window keeps its full 768 px height and
    // hangs off the top edge instead of shrinking.
    verifyView(engine, 0.625, "vertical centred second");
    const QRectF first = m_window->moveResizeGeometry();
    QVERIFY2(qAbs(first.y() + 640.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(first.height() - 768.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));
    QVERIFY2(qAbs(first.y() + first.height() - 128.0) < 1.0,
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(first))));

    RootTile *root = m_tileManager->rootTile(m_desktop);
    QVERIFY(root);
    Tile *firstTile = root->tileForWindow(m_window);
    QVERIFY(firstTile);
    QVERIFY2(qAbs(firstTile->relativeGeometry().y() + 0.625) < 1e-6,
             qPrintable(QStringLiteral("w1 tile y %1").arg(firstTile->relativeGeometry().y())));
    QVERIFY2(qAbs(firstTile->relativeGeometry().height() - 0.75) < 1e-6,
             qPrintable(QStringLiteral("w1 tile height %1").arg(firstTile->relativeGeometry().height())));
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
    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Centring the first column produces a negative offset; the second column
    // straddles the right edge and the third is parked. The straddler keeps its
    // real width: it is confined to the first output via tiledOutput() rather
    // than cropped, so its overhang is never painted on the second output.
    engine->focusColumn(0);
    verifyView(engine, -0.25, "centred first");

    for (Window *window : {m_window, m_window2, m_window3}) {
        QCOMPARE(window->tiledOutput(), m_output);
    }

    const RectF firstGeom = m_window->moveResizeGeometry();
    const RectF straddleGeom = m_window2->moveResizeGeometry();
    QVERIFY2(straddleGeom.intersects(secondGeometry),
             qPrintable(QStringLiteral("geometry %1 does not straddle the edge").arg(geomStr(straddleGeom))));
    QVERIFY2(qAbs(straddleGeom.width() - firstGeom.width()) <= 1.0,
             qPrintable(QStringLiteral("straddling geometry %1 was cropped (first column %2)")
                            .arg(geomStr(straddleGeom), geomStr(firstGeom))));

    // The fully off-view column is parked away from every output.
    QVERIFY2(!m_window3->moveResizeGeometry().intersects(secondGeometry),
             qPrintable(QStringLiteral("geometry %1 bleeds onto the second output")
                            .arg(geomStr(m_window3->moveResizeGeometry()))));

    // Focusing the middle column puts the first over the left edge. No output
    // sits on that side, so it keeps its true width off-screen and stays
    // confined to its own output.
    engine->focusColumn(1);
    verifyView(engine, 0.25, "centred middle");
    QVERIFY2(rectNear(m_window->moveResizeGeometry(), -320, 0, 640, 1024),
             qPrintable(QStringLiteral("w1 geometry %1").arg(geomStr(m_window->moveResizeGeometry()))));
    for (Window *window : {m_window, m_window2, m_window3}) {
        QCOMPARE(window->tiledOutput(), m_output);
    }
}

void TilingEmergeTest::testSideParkingFallsBackOnSecondOutput()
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
    engine->setEmergeParkSideways(true);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    createTiledWindow(&m_surface3, &m_shellSurface3, &m_window3);

    // Focusing the first column would side-park the third over the second
    // output; the sweep rejects it and that column parks below the union.
    engine->focusColumn(0);
    verifyView(engine, 0.0, "focus first");
    QVERIFY2(m_window3->moveResizeGeometry().top() >= 1024.0,
             qPrintable(QStringLiteral("w3 geometry %1").arg(geomStr(m_window3->moveResizeGeometry()))));

    for (Window *window : {m_window, m_window2, m_window3}) {
        QVERIFY2(!window->moveResizeGeometry().intersects(secondGeometry),
                 qPrintable(QStringLiteral("geometry %1 bleeds onto the second output")
                                .arg(geomStr(window->moveResizeGeometry()))));
    }
}

void TilingEmergeTest::testSecondOutputDiagonalAllowsOverhang()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 1024, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    // The second output may move to its new position asynchronously; look it
    // up fresh on every attempt in case the output objects are recreated.
    const auto secondAtDiagonal = []() -> LogicalOutput * {
        for (LogicalOutput *output : workspace()->outputs()) {
            if (output->geometryF().x() >= 1280.0 && output->geometryF().y() >= 1024.0) {
                return output;
            }
        }
        return nullptr;
    };
    QTRY_VERIFY2(secondAtDiagonal(), "second output did not reach the diagonal position");
    LogicalOutput *secondOutput = secondAtDiagonal();
    QVERIFY(secondOutput);
    const RectF secondGeometry = secondOutput->geometryF();

    m_output = workspace()->activeOutput();
    QVERIFY(m_output);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);
    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);

    // Focusing the first centres it and leaves the second with a trailing
    // overhang past x=1280. The second output starts at y=1024, so the band
    // does not overlap it vertically and the true width is kept.
    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first");
    const QRectF second = m_window2->moveResizeGeometry();
    QVERIFY2(rectNear(second, 1120, 0, 960, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(second))));
    QVERIFY2(!second.intersects(secondGeometry),
             qPrintable(QStringLiteral("w2 geometry %1 bleeds onto the second output")
                            .arg(geomStr(second))));
}

void TilingEmergeTest::testStraddlerOutputIdentity()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *outputA = workspace()->activeOutput();
    QVERIFY(outputA);
    LogicalOutput *outputB = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            outputB = output;
            break;
        }
    }
    QVERIFY(outputB);

    m_output = outputA;
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    // Match the tile size so the client geometry follows synchronously, which
    // makes the hit-test assertions below meaningful.
    createTiledWindowWithSize(&m_surface, &m_shellSurface, &m_window, QSize(960, 1024));
    createTiledWindowWithSize(&m_surface2, &m_shellSurface2, &m_window2, QSize(960, 1024));

    // Focusing the first column leaves the second straddling the seam: its
    // tile belongs to output A while its centre lies on output B.
    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first");
    const RectF straddle = m_window2->moveResizeGeometry();
    QVERIFY2(rectNear(straddle, 1120, 0, 960, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(straddle))));
    QVERIFY2(outputB->geometryF().contains(straddle.center()),
             qPrintable(QStringLiteral("w2 centre %1,%2 not on output B").arg(straddle.center().x()).arg(straddle.center().y())));

    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->output(), outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);
    QVERIFY(m_window2->isOnOutput(outputA));
    QVERIFY(!m_window2->isOnOutput(outputB));

    // Input inside output A hits the window; input over the overhang on B misses.
    QVERIFY2(m_window2->hitTest(QPointF(1200, 100)),
             "straddler should hit-test inside its own output");
    QVERIFY2(!m_window2->hitTest(QPointF(1300, 100)),
             "straddler should not hit-test over the neighbouring output");

    // Maximizing uses output A's area even though the window centre is on B.
    m_window2->setMaximize(true, true);
    QCOMPARE(m_window2->requestedMaximizeMode(), MaximizeFull);
    ackUntilMaximize(m_window2, m_surface2.get(), m_shellSurface2.get(), MaximizeFull);
    QCOMPARE(m_window2->maximizeMode(), MaximizeFull);
    const RectF maximized = m_window2->moveResizeGeometry();
    const RectF areaA = workspace()->clientArea(MaximizeArea, outputA);
    QVERIFY2(rectNear(maximized, areaA.x(), areaA.y(), areaA.width(), areaA.height()),
             qPrintable(QStringLiteral("maximized geometry %1, want A area %2")
                            .arg(geomStr(maximized), geomStr(areaA))));
    m_window2->setMaximize(false, false);
    QCOMPARE(m_window2->requestedMaximizeMode(), MaximizeRestore);
    ackUntilMaximize(m_window2, m_surface2.get(), m_shellSurface2.get(), MaximizeRestore);
    QCOMPARE(m_window2->maximizeMode(), MaximizeRestore);
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->output(), outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);

    // Activating the straddler keeps the active output on its tiled output.
    workspace()->activateWindow(m_window);
    workspace()->setActiveOutput(outputB);
    QCOMPARE(workspace()->activeOutput(), outputB);
    workspace()->activateWindow(m_window2);
    QTRY_COMPARE(workspace()->activeOutput(), outputA);
}

void TilingEmergeTest::testStraddlerReaddsOnTiledOutput()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *outputA = workspace()->activeOutput();
    QVERIFY(outputA);
    LogicalOutput *outputB = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            outputB = output;
            break;
        }
    }
    QVERIFY(outputB);

    m_output = outputA;
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindowWithSize(&m_surface, &m_shellSurface, &m_window, QSize(960, 1024));
    createTiledWindowWithSize(&m_surface2, &m_shellSurface2, &m_window2, QSize(960, 1024));

    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first");
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->output(), outputA);
    QVERIFY(m_window2->moveResizeGeometry().intersects(outputB->geometryF()));

    // Minimize detaches the straddler; unminimize must re-add it to output A,
    // not to the output its geometry centre rests on.
    m_window2->setMinimized(true);
    QVERIFY(m_window2->isMinimized());
    QTRY_VERIFY(!engine->windows().contains(m_window2));
    m_window2->setMinimized(false);
    QVERIFY(!m_window2->isMinimized());
    QTRY_VERIFY(engine->windows().contains(m_window2));
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->output(), outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);

    // Re-establish the straddle for the maximize/unmaximize round-trip.
    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first again");
    QVERIFY(m_window2->moveResizeGeometry().intersects(outputB->geometryF()));

    m_window2->setMaximize(true, true);
    QCOMPARE(m_window2->requestedMaximizeMode(), MaximizeFull);
    ackUntilMaximize(m_window2, m_surface2.get(), m_shellSurface2.get(), MaximizeFull);
    QCOMPARE(m_window2->maximizeMode(), MaximizeFull);
    QTRY_VERIFY(!engine->windows().contains(m_window2));

    m_window2->setMaximize(false, false);
    QCOMPARE(m_window2->requestedMaximizeMode(), MaximizeRestore);
    ackUntilMaximize(m_window2, m_surface2.get(), m_shellSurface2.get(), MaximizeRestore);
    QCOMPARE(m_window2->maximizeMode(), MaximizeRestore);
    QTRY_VERIFY(engine->windows().contains(m_window2));
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->output(), outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);
}

void TilingEmergeTest::testStraddlerSendToOutput()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *outputA = workspace()->activeOutput();
    QVERIFY(outputA);
    LogicalOutput *outputB = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            outputB = output;
            break;
        }
    }
    QVERIFY(outputB);

    m_output = outputA;
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindowWithSize(&m_surface, &m_shellSurface, &m_window, QSize(960, 1024));
    createTiledWindowWithSize(&m_surface2, &m_shellSurface2, &m_window2, QSize(960, 1024));

    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first");
    const RectF original = m_window2->moveResizeGeometry();
    QVERIFY2(rectNear(original, 1120, 0, 960, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(original))));
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);

    // Sending to the output that already owns the tile is a true no-op; with
    // centre-based identity this used to compare against B and move the window.
    m_window2->sendToOutput(outputA);
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QCOMPARE(m_window2->output(), outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);
    QVERIFY2(rectNear(m_window2->moveResizeGeometry(), 1120, 0, 960, 1024),
             qPrintable(QStringLiteral("w2 geometry %1").arg(geomStr(m_window2->moveResizeGeometry()))));
    QVERIFY(engine->windows().contains(m_window2));

    // Sending to B now moves the window and forgets the tile on A.
    m_window2->sendToOutput(outputB);
    QVERIFY2(m_window2->output() == outputB,
             qPrintable(QStringLiteral("output %1 is not output B").arg(m_window2->output() ? m_window2->output()->name() : QStringLiteral("<null>"))));
    QCOMPARE(m_window2->moveResizeOutput(), outputB);
    QVERIFY(m_window2->moveResizeGeometry().intersects(outputB->geometryF()));
    QVERIFY2(!engine->windows().contains(m_window2),
             "old output's engine should have forgotten the moved window");

    // Sending back to A lands on A again.
    m_window2->sendToOutput(outputA);
    QCOMPARE(m_window2->moveResizeOutput(), outputA);
    QVERIFY(m_window2->moveResizeGeometry().intersects(outputA->geometryF()));
}

void TilingEmergeTest::testConfinedWindowScanoutPredicate()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QTRY_COMPARE(workspace()->outputs().size(), 2);
    workspace()->setActiveOutput(QPoint(640, 512));

    LogicalOutput *outputA = workspace()->activeOutput();
    QVERIFY(outputA);
    LogicalOutput *outputB = nullptr;
    for (LogicalOutput *output : workspace()->outputs()) {
        if (output->geometryF().x() >= 1280.0) {
            outputB = output;
            break;
        }
    }
    QVERIFY(outputB);

    m_output = outputA;
    m_tileManager = workspace()->tileManager(m_output);
    QVERIFY(m_tileManager);
    TilingController *controller = workspace()->tilingController();
    QVERIFY(controller);
    controller->setLayout(LayoutEngine::LayoutKind::Emerge);
    if (RootTile *root = m_tileManager->rootTile(m_desktop)) {
        root->setGapBetween(0);
        root->setGapMargins(QMarginsF(0, 0, 0, 0));
    }

    EmergeLayoutEngine *engine = emergeEngine();
    QVERIFY(engine);
    engine->setEmergeColumnPolicy(1);
    engine->setEmergeScrollMode(1);
    engine->setEmergeDefaultColumnWidth(0.75);

    createTiledWindow(&m_surface, &m_shellSurface, &m_window);
    createTiledWindow(&m_surface2, &m_shellSurface2, &m_window2);
    engine->focusColumn(0);
    verifyView(engine, -0.125, "centred first");
    QCOMPARE(m_window2->tiledOutput(), outputA);
    QVERIFY(m_window2->moveResizeGeometry().intersects(outputB->geometryF()));

    // Use the primary full-output views when the compositor provides them, and
    // fall back to explicit full-output SceneViews for the same outputs.
    const auto viewForOutput = [](LogicalOutput *output) -> SceneView * {
        const QList<RenderView *> views = kwinApp()->scene()->views();
        for (RenderView *view : views) {
            auto *sceneView = qobject_cast<SceneView *>(view);
            if (sceneView && sceneView->logicalOutput() == output && sceneView->confinementOutput() == output) {
                return sceneView;
            }
        }
        return nullptr;
    };
    SceneView *viewA = viewForOutput(outputA);
    SceneView *viewB = viewForOutput(outputB);
    std::unique_ptr<SceneView> fallbackA;
    std::unique_ptr<SceneView> fallbackB;
    if (!viewA) {
        fallbackA = std::make_unique<SceneView>(kwinApp()->scene(), outputA, nullptr, nullptr);
        fallbackA->setViewport(outputA->geometryF());
        viewA = fallbackA.get();
    }
    if (!viewB) {
        fallbackB = std::make_unique<SceneView>(kwinApp()->scene(), outputB, nullptr, nullptr);
        fallbackB->setViewport(outputB->geometryF());
        viewB = fallbackB.get();
    }
    QVERIFY(viewA);
    QVERIFY(viewB);
    QCOMPARE(viewA->confinementOutput(), outputA);
    QCOMPARE(viewB->confinementOutput(), outputB);

    WindowItem *item = m_window2->windowItem();
    QVERIFY(item);
    QVERIFY2(!WorkspaceScene::isConfinedAway(viewA, item),
             "window rendered on its own output must not be confined away");
    QVERIFY2(WorkspaceScene::isConfinedAway(viewB, item),
             "window confined to output A must be confined away on output B's view");
}

} // namespace KWin

WAYLANDTEST_MAIN(KWin::TilingEmergeTest)
#include "tiling_emerge_test.moc"
