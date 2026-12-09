#pragma once

#include "ClientUser.h"
#include <QAction>
#include <QByteArray>
#include <QLocale>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPalette>
#include <QPainter>
#include <QPointer>
#include <QDockWidget>
#include <QResizeEvent>
#include <QSet>
#include <QStatusBar>
#include <QSplitter>
#include <QTimer>
#include <QToolBar>
#include <QToolTip>
#include <QWidget>
#include <windows.h>

extern "C" __declspec(dllexport) BOOL __cdecl mumble_screenShareFullscreenV1(BOOL enabled);
extern "C" void __cdecl mumble_screenShareRequestShareV1();

namespace {
constexpr UINT WatchScreenShare = WM_APP + 6;
constexpr UINT LayoutScreenShare = WM_APP + 7;

class ScreenShareHost final : public QWidget {
public:
    using QWidget::QWidget;

    HWND panel() {
        return FindWindowExW(reinterpret_cast<HWND>(winId()), nullptr, L"MumbleScreensharePluginV1", nullptr);
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        layoutPanel();
    }
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        QTimer::singleShot(0, this, [this] { layoutPanel(); });
    }
    void hideEvent(QHideEvent *event) override {
        QWidget::hideEvent(event);
        if (const auto child = panel()) PostMessageW(child, LayoutScreenShare, 0, 0);
    }

private:
    void layoutPanel() {
        RECT area{};
        const auto child = panel();
        if (child && GetClientRect(reinterpret_cast<HWND>(winId()), &area)) {
            SetWindowPos(child, nullptr, 0, 0, area.right, area.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
            PostMessageW(child, LayoutScreenShare, 0, 0);
        }
    }
};

QPointer<ScreenShareHost> screenShareHost;
QPointer<UserModel> screenShareModel;
QSet<unsigned> screenSharingUsers;
QPointer<QAction> screenShareAction;
QPointer<MainWindow> screenShareWindow;
QPointer<QSplitter> screenShareSplit;
struct ChatDockLayout {
    QPointer<QDockWidget> dock;
    QSize size;
};
QList<ChatDockLayout> hiddenChatDocks;
QList<QPointer<QWidget>> hiddenInFullscreen;
QList<int> previousSplitSizes;
Qt::WindowStates previousWindowState;
LONG_PTR previousWindowStyle = 0;
bool screenShareFullscreen = false;
QByteArray screenShareLocale;

void hideScreenShareChatDocks() {
    if (!screenShareWindow || !hiddenChatDocks.isEmpty()) return;
    for (auto *dock : {screenShareWindow->qdwLog, screenShareWindow->qdwChat}) {
        if (dock->isHidden()) continue;
        hiddenChatDocks.append(ChatDockLayout{dock, dock->size()});
    }
    for (const auto &layout : hiddenChatDocks) if (layout.dock) layout.dock->hide();
}

void restoreScreenShareChatDocks() {
    if (!screenShareWindow || hiddenChatDocks.isEmpty()) return;
    QList<ChatDockLayout> previous;
    previous.swap(hiddenChatDocks);
    QList<QDockWidget *> docked;
    QList<int> widths;
    QList<int> heights;
    for (const auto &layout : previous) {
        if (!layout.dock) continue;
        layout.dock->show();
        if (!layout.dock->isFloating() && !layout.size.isEmpty()) {
            docked.append(layout.dock);
            widths.append(layout.size.width());
            heights.append(layout.size.height());
        }
    }
    if (!docked.isEmpty()) {
        screenShareWindow->resizeDocks(docked, widths, Qt::Horizontal);
        screenShareWindow->resizeDocks(docked, heights, Qt::Vertical);
    }
}

bool setScreenSharePaneVisible(bool visible) {
    if (!screenShareHost) return false;
    if (visible) {
        hideScreenShareChatDocks();
        screenShareHost->show();
    } else {
        if (screenShareFullscreen) mumble_screenShareFullscreenV1(FALSE);
        screenShareHost->hide();
        restoreScreenShareChatDocks();
    }
    if (screenShareAction) screenShareAction->setChecked(visible);
    return true;
}
}

QIcon screenShareIcon(const QColor &color) {
    QIcon result;
    for (const int size : {16, 24, 32, 48}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(size / 24.0, size / 24.0);
        painter.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawRoundedRect(QRectF(2.5, 3.5, 19, 13), 1.5, 1.5);
        painter.drawLine(QPointF(12, 16.5), QPointF(12, 20.5));
        painter.drawLine(QPointF(8, 20.5), QPointF(16, 20.5));
        result.addPixmap(pixmap);
    }
    return result;
}

namespace {
QIcon toolbarShareIcon(const QColor &color) {
    QIcon result;
    for (const int size : {16, 24, 32, 48}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(size / 24.0, size / 24.0);
        painter.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawRoundedRect(QRectF(2.5, 3.5, 19, 13), 1.5, 1.5);
        painter.drawLine(QPointF(8, 20.5), QPointF(16, 20.5));
        painter.drawLine(QPointF(12, 16.5), QPointF(12, 20.5));
        painter.drawLine(QPointF(12, 13.5), QPointF(12, 7));
        painter.drawLine(QPointF(12, 7), QPointF(9, 10));
        painter.drawLine(QPointF(12, 7), QPointF(15, 10));
        result.addPixmap(pixmap);
    }
    return result;
}

void addScreenSharePane(MainWindow *window) {
    auto *split = new QSplitter(Qt::Horizontal, window);
    auto *tree = window->takeCentralWidget();
    split->addWidget(tree);
    auto *host = new ScreenShareHost(split);
    host->setAttribute(Qt::WA_NativeWindow);
    host->setMinimumSize(320, 220);
    split->addWidget(host);
    split->setChildrenCollapsible(false);
    split->setStretchFactor(1, 1);
    window->setCentralWidget(split);
    host->hide();

    auto *action = window->qmSelf->addAction(toolbarShareIcon(window->palette().color(QPalette::WindowText)),
                                             MainWindow::tr("Share Screen"));
    action->setCheckable(true);
    action->setToolTip(MainWindow::tr("Choose a window or screen to share"));
    window->qtIconToolbar->addAction(action);
    QObject::connect(action, &QAction::triggered, host, [host, action] {
        action->setChecked(!host->isHidden());
        mumble_screenShareRequestShareV1();
    });
    QObject::connect(host, &QObject::destroyed, window, [] {
        screenShareHost = nullptr;
        screenShareModel = nullptr;
        screenSharingUsers.clear();
        screenShareAction = nullptr;
        hiddenChatDocks.clear();
        hiddenInFullscreen.clear();
        screenShareFullscreen = false;
    });
    screenShareHost = host;
    screenShareModel = window->pmModel;
    screenShareAction = action;
    screenShareWindow = window;
    screenShareSplit = split;
}
}

bool screenShareUserIsLive(unsigned session) {
    return screenSharingUsers.contains(session);
}

void setScreenShareLocale(const QLocale &locale) {
    screenShareLocale = locale.bcp47Name().toLatin1();
}

extern "C" __declspec(dllexport) const char *__cdecl mumble_screenShareLocaleV1() {
    return screenShareLocale.constData();
}

extern "C" __declspec(dllexport) HWND __cdecl mumble_screenShareHostV1(BOOL reveal) {
    if (!screenShareHost) return nullptr;
    if (reveal) setScreenSharePaneVisible(true);
    return reinterpret_cast<HWND>(screenShareHost->winId());
}

extern "C" __declspec(dllexport) BOOL __cdecl mumble_screenShareSetPaneVisibleV1(BOOL visible) {
    return setScreenSharePaneVisible(visible != FALSE) ? TRUE : FALSE;
}

extern "C" __declspec(dllexport) void __cdecl mumble_screenShareNoticeV1(const wchar_t *message) {
    if (!screenShareWindow || !screenShareWindow->isVisible() || !message) return;
    auto *anchor = screenShareWindow->qtIconToolbar->widgetForAction(screenShareAction);
    if (!anchor || !anchor->isVisible()) anchor = screenShareWindow;
    const auto position = anchor->mapToGlobal(QPoint(0, anchor->rect().bottom() + 1));
    QToolTip::showText(position, QString::fromWCharArray(message), anchor, QRect(), 7000);
}

extern "C" __declspec(dllexport) BOOL __cdecl mumble_screenShareFullscreenV1(BOOL enabled) {
    if (!screenShareWindow || !screenShareHost || !screenShareSplit) return FALSE;
    if (screenShareFullscreen == (enabled != FALSE)) return TRUE;
    screenShareFullscreen = enabled != FALSE;
    const auto window = reinterpret_cast<HWND>(screenShareWindow->winId());
    if (enabled) {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
            screenShareFullscreen = false;
            return FALSE;
        }
        previousWindowState = screenShareWindow->windowState();
        previousWindowStyle = GetWindowLongPtrW(window, GWL_STYLE);
        previousSplitSizes = screenShareSplit->sizes();
        QList<QWidget *> chrome{screenShareSplit->widget(0), screenShareWindow->menuWidget()};
        // QMainWindow::statusBar() would create one in a client that has none.
        if (auto *status = screenShareWindow->findChild<QStatusBar *>(QString(), Qt::FindDirectChildrenOnly)) {
            chrome.append(status);
        }
        for (auto *dock : screenShareWindow->findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (!dock->isFloating()) chrome.append(dock);
        }
        for (auto *bar : screenShareWindow->findChildren<QToolBar *>(QString(), Qt::FindDirectChildrenOnly)) chrome.append(bar);
        for (auto *widget : chrome) {
            if (!widget || widget->isHidden()) continue;
            hiddenInFullscreen.append(widget);
            widget->hide();
        }
        screenShareWindow->showFullScreen();
        const auto bounds = monitor.rcMonitor;
        const int width = bounds.right - bounds.left;
        SetWindowLongPtrW(window, GWL_STYLE, GetWindowLongPtrW(window, GWL_STYLE) & ~(WS_CAPTION | WS_THICKFRAME));
        SetWindowPos(window, nullptr, bounds.left, bounds.top, width, bounds.bottom - bounds.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER);
    } else {
        screenShareWindow->setWindowState(previousWindowState);
        SetWindowLongPtrW(window, GWL_STYLE, previousWindowStyle);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOMOVE | SWP_NOSIZE);
        for (const auto &widget : hiddenInFullscreen) if (widget) widget->show();
        hiddenInFullscreen.clear();
        screenShareSplit->setSizes(previousSplitSizes);
    }
    return TRUE;
}

extern "C" __declspec(dllexport) BOOL __cdecl mumble_screenShareDarkV1() {
    const auto style = Global::get().s.themeStyleName;
    if (style.compare(QStringLiteral("Dark"), Qt::CaseInsensitive) == 0) return TRUE;
    if (style.compare(QStringLiteral("Lite"), Qt::CaseInsensitive) == 0) return FALSE;
    return screenShareHost && screenShareHost->palette().color(QPalette::Window).lightness() < 128;
}

extern "C" __declspec(dllexport) void __cdecl mumble_screenShareSetLiveV1(const unsigned *users, unsigned count) {
    if (!users && count) return;
    QSet<unsigned> current;
    for (unsigned i = 0; i < count; ++i) current.insert(users[i]);
    const auto changed = (screenSharingUsers - current) | (current - screenSharingUsers);
    screenSharingUsers = std::move(current);
    if (!screenShareModel) return;
    for (const auto id : changed) {
        if (auto *user = ClientUser::get(id)) {
            const auto idx = screenShareModel->index(user);
            if (idx.isValid()) {
                emit screenShareModel->dataChanged(idx, idx.sibling(idx.row(), 1), {Qt::DisplayRole, Qt::AccessibleTextRole});
            }
        }
    }
}
