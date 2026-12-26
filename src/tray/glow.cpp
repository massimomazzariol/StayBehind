// Limits: main taskbar only; with several buttons for one program (never combined) the first one is lit; if Windows
// changes the names used here the button is not found and only the yellow line stays.
#include "glow.h"
#include <shobjidl.h>
#include <algorithm>
#include <cmath>
#include <iterator>
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "oleaut32.lib")
using Microsoft::WRL::ComPtr;

static const wchar_t kGlowClass[] = L"StayBehindGlow", kTaskbar[] = L"Shell_TrayWnd", kIdPrefix[] = L"Appid: ";
static const ULONGLONG kFindMs = 5000;   // a search through the taskbar costs about 35 ms: not more often than this
static const int kRed = 255, kGreen = 200, kBlue = 40;   // the light
static const float kBrightest = 0.65f;   // opacity of the ring at full strength
static const float kRing = 0.72f;        // where the ring is, 0 = centre of the button, 1 = its edge: just around the icon
static const float kInside = 0.08f;      // light left over the icon itself, part of the ring's

// Undocumented, used by the shell: the program id behind a window, the same the taskbar groups by
struct __declspec(uuid("DE25675A-72DE-44b4-9373-05170450C140")) IApplicationResolver : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcut(IShellItem*, LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcutObject(IUnknown*, LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForWindow(HWND, LPWSTR*, BOOL*, BOOL*, BOOL*) = 0;
};
static const CLSID kResolver = { 0x660b90c8, 0x73a9, 0x4b58, { 0x8c, 0xae, 0x35, 0x5b, 0x7f, 0x55, 0x34, 0x1b } };

Glow::Glow(HWND app)
{
    ComPtr<IApplicationResolver> resolver; LPWSTR s = nullptr;
    if (SUCCEEDED(CoCreateInstance(kResolver, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&resolver))) &&
        SUCCEEDED(resolver->GetAppIDForWindow(app, &s, nullptr, nullptr, nullptr)) && s) id = std::wstring(kIdPrefix) + s;
    CoTaskMemFree(s);
    CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&automation));
}

Glow::~Glow()
{
    if (wnd) DestroyWindow(wnd);
    if (dc) { if (bitmap) { SelectObject(dc, old); DeleteObject(bitmap); } DeleteDC(dc); }
}

bool Glow::Locate()   // the button known already: cheap
{
    BSTR s = nullptr;
    const bool same = button && SUCCEEDED(button->get_CurrentAutomationId(&s)) && s && id == s &&   // buttons are reused for other programs
                      SUCCEEDED(button->get_CurrentBoundingRectangle(&at)) && !IsRectEmpty(&at);
    SysFreeString(s);
    return same;
}

void Glow::Look(ULONGLONG now)
{
    if (id.empty() || !automation) return;
    if (!Locate()) {
        button.Reset(); at = {};
        if (now < nextFind) return;
        nextFind = now + kFindMs;
        HWND bar = FindWindowW(kTaskbar, nullptr);
        ComPtr<IUIAutomationElement> root; ComPtr<IUIAutomationCondition> named;
        VARIANT v; v.vt = VT_BSTR; v.bstrVal = SysAllocString(id.c_str());
        if (bar && SUCCEEDED(automation->ElementFromHandle(bar, &root)) && root &&
            SUCCEEDED(automation->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, &named)))
            root->FindFirst(TreeScope_Descendants, named.Get(), &button);
        VariantClear(&v);
        if (!Locate()) { button.Reset(); at = {}; return; }
    }
    // the taskbar is always on top too, and a click on it puts it above us
    if (wnd && shown) SetWindowPos(wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool Glow::Paint(SIZE size)   // once per size; afterwards only the opacity changes
{
    if (bitmap && size.cx == painted.cx && size.cy == painted.cy) return true;
    if (!dc && (dc = CreateCompatibleDC(nullptr)) == nullptr) return false;
    if (bitmap) { SelectObject(dc, old); DeleteObject(bitmap); bitmap = nullptr; }
    BITMAPINFO bi{}; bi.bmiHeader = { sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB };
    DWORD* px = nullptr;
    bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
    if (!bitmap) return false;
    old = SelectObject(dc, bitmap);
    painted = size; alpha = -1;
    const float cx = (size.cx - 1) / 2.0f, cy = (size.cy - 1) / 2.0f, half = (std::min)(size.cx, size.cy) / 2.0f;
    for (int y = 0; y < size.cy; ++y)
        for (int x = 0; x < size.cx; ++x) {
            const float r = std::hypot(x - cx, y - cy) / half;
            auto soft = [](float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); };
            const float light = r < kRing ? kInside + (1 - kInside) * soft(r / kRing) : soft((1 - r) / (1 - kRing));
            auto part = [&](int c) { return static_cast<DWORD>(std::lround(c * light * kBrightest)); };   // premultiplied
            px[y * size.cx + x] = part(255) << 24 | part(kRed) << 16 | part(kGreen) << 8 | part(kBlue);
        }
    return true;
}

void Glow::Draw(float strength)
{
    HWND over = nullptr;
    if (!IsRectEmpty(&at)) over = WindowFromPoint({ (at.left + at.right) / 2, (at.top + at.bottom) / 2 });   // never our own: clicks go through it
    const bool show = over && GetAncestor(over, GA_ROOT) == FindWindowW(kTaskbar, nullptr);
    if (show) {
        if (!wnd) {
            WNDCLASSW c{}; c.lpfnWndProc = DefWindowProcW; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = kGlowClass;
            RegisterClassW(&c);   // from the second light on it exists already
            wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kGlowClass, L"",
                                  WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, c.hInstance, nullptr);
        }
        SIZE size{ at.right - at.left, at.bottom - at.top };
        if (!wnd || !Paint(size)) return;
        const int a = std::clamp(static_cast<int>(std::lround(strength * 255)), 0, 255);
        if (a != alpha || at.left != drawnAt.x || at.top != drawnAt.y) {
            POINT to{ at.left, at.top }, from{};
            BLENDFUNCTION b{ AC_SRC_OVER, 0, static_cast<BYTE>(a), AC_SRC_ALPHA };
            if (UpdateLayeredWindow(wnd, nullptr, &to, &size, dc, &from, 0, &b, ULW_ALPHA)) { alpha = a; drawnAt = to; }
        }
    }
    if (wnd && show != shown) {
        if (show) SetWindowPos(wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else ShowWindow(wnd, SW_HIDE);
        shown = show;
    }
}
