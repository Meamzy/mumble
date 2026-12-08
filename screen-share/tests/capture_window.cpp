#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>
#include <cmath>
#include <cstdint>
#include <cwchar>
namespace {
bool animatedPreview = false;
bool measureMotion = false;
bool fullscreenPreview = false;
bool showEdgeMarkers = true;
RECT windowedBounds{};
LONG_PTR windowedStyle = 0;
using Clock = std::chrono::steady_clock;
const auto animationStart = Clock::now();
auto animationFrame = animationStart;

RECT clockBounds(const RECT& area) {
    return {22, area.bottom - 46, 230, area.bottom - 16};
}

RECT movingBlock(const RECT& area, Clock::time_point frame) {
    constexpr double cycle = 20.0;
    constexpr double twoPi = 6.283185307179586;
    const auto seconds = std::chrono::duration<double>(frame - animationStart).count();
    const double angle = seconds * twoPi / cycle;
    const double centerX = area.right / 2.0;
    const double centerY = 76 + (area.bottom - 76) / 2.0;
    const double horizontalRoom = (std::max)(0.0, centerX - 92.0);
    // The sample follows a steady circular path during cadence measurements.
    const double radius = measureMotion
        ? (std::max)(0.0, (std::min)(horizontalRoom, centerY - 137.0)) : horizontalRoom;
    const int x = static_cast<int>(centerX + radius * std::sin(angle));
    const int y = static_cast<int>(centerY + (measureMotion ? radius * std::cos(angle) : 0.0));
    return {x - 75, y - 45, x + 75, y + 45};
}

void advanceAnimation(HWND window) {
    RECT area{};
    if (!GetClientRect(window, &area) || IsRectEmpty(&area)) return;
    const auto nextFrame = Clock::now();
    const auto previous = movingBlock(area, animationFrame);
    const auto next = movingBlock(area, nextFrame);
    if (!EqualRect(&previous, &next)) {
        RECT damage{};
        UnionRect(&damage, &previous, &next);
        InvalidateRect(window, &damage, FALSE);
    }
    const auto elapsed = [=](Clock::time_point frame) {
        return std::chrono::duration_cast<std::chrono::seconds>(frame - animationStart).count();
    };
    if (elapsed(nextFrame) != elapsed(animationFrame)) {
        const auto clock = clockBounds(area);
        InvalidateRect(window, &clock, FALSE);
    }
    animationFrame = nextFrame;
    UpdateWindow(window);
}

void setFullscreenPreview(HWND window, bool enabled) {
    if (fullscreenPreview == enabled) return;
    RECT bounds = windowedBounds;
    if (enabled) {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return;
        GetWindowRect(window, &windowedBounds);
        windowedStyle = GetWindowLongPtrW(window, GWL_STYLE);
        bounds = monitor.rcMonitor;
    }
    fullscreenPreview = enabled;
    SetWindowLongPtrW(window, GWL_STYLE, enabled ? WS_POPUP | WS_VISIBLE : windowedStyle);
    SetWindowPos(window, HWND_TOP, bounds.left, bounds.top,
                 bounds.right - bounds.left, bounds.bottom - bounds.top,
                 SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    InvalidateRect(window, nullptr, FALSE);
}

void drawEdgeMarkers(HDC dc, const RECT& area) {
    constexpr int thickness = 16;
    const RECT edges[] = {
        {0, 0, area.right, thickness},
        {area.right - thickness, 0, area.right, area.bottom},
        {0, area.bottom - thickness, area.right, area.bottom},
        {0, 0, thickness, area.bottom},
    };
    const COLORREF colors[] = {
        fullscreenPreview ? RGB(225, 45, 202) : RGB(231, 40, 35),
        RGB(34, 208, 74), RGB(43, 74, 233), RGB(228, 202, 39),
    };
    for (size_t edge = 0; edge < 4; ++edge) {
        const auto brush = CreateSolidBrush(colors[edge]);
        FillRect(dc, &edges[edge], brush);
        DeleteObject(brush);
    }
}

void drawBackdrop(HDC dc, const RECT& area) {
    const int width = area.right;
    const int height = area.bottom;
    const auto background = CreateSolidBrush(RGB(32, 68, 102));
    FillRect(dc, &area, background);
    DeleteObject(background);

    RECT bar{0, 0, width, 76};
    const auto header = CreateSolidBrush(RGB(22, 38, 48));
    FillRect(dc, &bar, header);
    DeleteObject(header);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(228, 238, 244));
    RECT title{22, 0, width - 18, bar.bottom};
    DrawTextW(dc, L"Mumble Screen Share   |   Motion and audio sample", -1, &title, DT_SINGLELINE | DT_VCENTER);

    const auto grid = CreatePen(PS_SOLID, 1, RGB(49, 90, 118));
    const auto oldPen = SelectObject(dc, grid);
    for (int x = 0; x < width; x += 64) { MoveToEx(dc, x, bar.bottom, nullptr); LineTo(dc, x, height); }
    for (int y = bar.bottom; y < height; y += 64) { MoveToEx(dc, 0, y, nullptr); LineTo(dc, width, y); }
    SelectObject(dc, oldPen);
    DeleteObject(grid);

    if (showEdgeMarkers) drawEdgeMarkers(dc, area);
}

class PreviewSurface {
public:
    ~PreviewSurface() { reset(); }

    bool resize(HDC target, const RECT& area) {
        reset();
        surface = CreateCompatibleDC(target);
        if (!surface) return false;
        bitmap = CreateCompatibleBitmap(target, area.right, area.bottom);
        if (!bitmap) return false;
        previous = SelectObject(surface, bitmap);
        return previous != nullptr;
    }

    HDC dc() const { return previous ? surface : nullptr; }

private:
    void reset() {
        if (previous) SelectObject(surface, previous);
        if (bitmap) DeleteObject(bitmap);
        if (surface) DeleteDC(surface);
        previous = nullptr;
        bitmap = nullptr;
        surface = nullptr;
    }

    HDC surface = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
};

void drawMotion(HDC dc, const RECT& area, const RECT& damage) {
    const auto block = movingBlock(area, animationFrame);
    RECT intersection{};
    if (IntersectRect(&intersection, &damage, &block)) {
        SetDCBrushColor(dc, RGB(110, 211, 166));
        FillRect(dc, &intersection, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    RECT counter = clockBounds(area);
    if (!IntersectRect(&intersection, &damage, &counter)) return;
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(animationFrame - animationStart).count();
    const auto clock = L"Motion clock  " + std::to_wstring(seconds) + L" s";
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, clock.c_str(), -1, &counter, DT_SINGLELINE | DT_VCENTER);
}

void copyRegion(HDC target, HDC source, const RECT& damage) {
    BitBlt(target, damage.left, damage.top, damage.right - damage.left, damage.bottom - damage.top,
           source, damage.left, damage.top, SRCCOPY);
}

void drawPreview(HDC dc, const RECT& area, const RECT& damage) {
    if (IsRectEmpty(&area) || IsRectEmpty(&damage)) return;
    static PreviewSurface backdrop;
    static PreviewSurface frame;
    static RECT size{};
    static bool fullscreen = false;
    static bool markers = false;
    bool redraw = fullscreen != fullscreenPreview || markers != showEdgeMarkers;
    if (!backdrop.dc() || !frame.dc() || !EqualRect(&size, &area)) {
        if (!backdrop.resize(dc, area) || !frame.resize(dc, area)) {
            drawBackdrop(dc, area);
            drawMotion(dc, area, damage);
            return;
        }
        size = area;
        redraw = true;
    }
    if (redraw) {
        drawBackdrop(backdrop.dc(), area);
        fullscreen = fullscreenPreview;
        markers = showEdgeMarkers;
    }
    // Present the completed dirty region in one copy so capture cannot see the background
    // restored while the moving block is still absent.
    copyRegion(frame.dc(), backdrop.dc(), damage);
    drawMotion(frame.dc(), area, damage);
    copyRegion(dc, frame.dc(), damage);
}

void reportPaintCadence(Clock::time_point paintStarted) {
    using Milliseconds = std::chrono::duration<double, std::milli>;
    static Clock::time_point presentedAnimation{};
    static Clock::time_point previous{};
    static Clock::time_point intervalStart{};
    static unsigned paints = 0;
    static double maxGap = 0;
    static double maxPaint = 0;
    if (animationFrame == presentedAnimation) return;
    presentedAnimation = animationFrame;
    const auto now = Clock::now();
    if (previous == Clock::time_point{}) {
        previous = intervalStart = now;
        return;
    }
    ++paints;
    maxGap = (std::max)(maxGap, Milliseconds(now - previous).count());
    maxPaint = (std::max)(maxPaint, Milliseconds(now - paintStarted).count());
    previous = now;
    const double elapsed = Milliseconds(now - intervalStart).count();
    if (elapsed < 5000) return;
    std::fprintf(stdout, "preview-paint elapsed_ms=%.2f frames=%u fps=%.2f max_gap_ms=%.2f max_paint_ms=%.2f\n",
                 elapsed, paints, 1000.0 * paints / elapsed, maxGap, maxPaint);
    std::fflush(stdout);
    intervalStart = now;
    paints = 0;
    maxGap = maxPaint = 0;
}

std::vector<char> tone() {
    constexpr uint32_t rate = 48000, samples = rate * 2, bytes = samples * 2;
    std::vector<char> data(44 + bytes);
    auto write = [&](size_t offset, uint32_t value, size_t count) {
        for (size_t i = 0; i < count; ++i) data[offset + i] = static_cast<char>(value >> (i * 8));
    };
    memcpy(data.data(), "RIFF", 4); write(4, 36 + bytes, 4); memcpy(data.data() + 8, "WAVEfmt ", 8);
    write(16, 16, 4); write(20, 1, 2); write(22, 1, 2); write(24, rate, 4);
    write(28, rate * 2, 4); write(32, 2, 2); write(34, 16, 2); memcpy(data.data() + 36, "data", 4); write(40, bytes, 4);
    for (uint32_t i = 0; i < samples; ++i) {
        const auto value = static_cast<int16_t>(2200 * sin(2 * 3.141592653589793 * 440 * i / rate));
        write(44 + i * 2, static_cast<uint16_t>(value), 2);
    }
    return data;
}
LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_APP + 21 && animatedPreview) {
        setFullscreenPreview(hwnd, w == 1);
        return 0;
    }
    if (message == WM_APP + 22 && animatedPreview) {
        showEdgeMarkers = w != 0;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if ((message == WM_COMMAND && LOWORD(w) == 1) || message == WM_APP + 20) {
        static const auto sound = tone();
        PlaySoundW(reinterpret_cast<LPCWSTR>(sound.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
        return 0;
    }
    if (message == WM_TIMER) {
        if (animatedPreview) advanceAnimation(hwnd);
        else InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (message == WM_PAINT) {
        const auto started = measureMotion ? Clock::now() : Clock::time_point{};
        PAINTSTRUCT paint{}; auto dc = BeginPaint(hwnd, &paint);
        RECT area{}; GetClientRect(hwnd, &area);
        if (animatedPreview) drawPreview(dc, area, paint.rcPaint);
        else {
            auto brush = CreateSolidBrush(RGB(32, 68, 102)); FillRect(dc, &area, brush); DeleteObject(brush);
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
            const auto text = L"Mumble sandbox capture test - " + std::to_wstring(GetTickCount64());
            DrawTextW(dc, text.c_str(), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        EndPaint(hwnd, &paint);
        if (measureMotion && !IsRectEmpty(&paint.rcPaint)) reportPaintCadence(started);
        return 0;
    }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hwnd, message, w, l);
}
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    measureMotion = std::wcscmp(arguments, L"--measure-motion") == 0;
    animatedPreview = measureMotion || std::wcscmp(arguments, L"--preview") == 0;
    WNDCLASSW cls{}; cls.hInstance = instance; cls.lpfnWndProc = WindowProc; cls.lpszClassName = L"MumbleCaptureTest";
    RegisterClassW(&cls);
    const DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    RECT dimensions{0, 0, 1920, 1080};
    if (animatedPreview) AdjustWindowRect(&dimensions, style, FALSE);
    auto window = CreateWindowW(cls.lpszClassName, L"Mumble-Screenshare-Test-Source", style,
        60, 60, animatedPreview ? dimensions.right - dimensions.left : 800,
        animatedPreview ? dimensions.bottom - dimensions.top : 450, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    if (!animatedPreview) {
        CreateWindowW(L"BUTTON", L"Play 440 Hz test tone (2 seconds)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            20, 20, 285, 32, window, reinterpret_cast<HMENU>(1), instance, nullptr);
    }
    if (animatedPreview) {
        const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                    TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (timer) {
            LARGE_INTEGER firstFrame{};
            firstFrame.QuadPart = -160'000;
            if (SetWaitableTimer(timer, &firstFrame, 16, nullptr, nullptr, FALSE)) {
                MSG message{};
                for (;;) {
                    const auto ready = MsgWaitForMultipleObjectsEx(1, &timer, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                    if (ready == WAIT_FAILED) break;
                    if (ready == WAIT_OBJECT_0) advanceAnimation(window);
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                        if (message.message == WM_QUIT) {
                            CloseHandle(timer);
                            return 0;
                        }
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                }
            }
            CloseHandle(timer);
        }
    }
    SetTimer(window, 1, animatedPreview ? 16 : 100, nullptr);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    return 0;
}
