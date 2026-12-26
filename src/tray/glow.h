// A soft light over a program's taskbar icon. A small window of ours that clicks go through: nothing goes into Explorer.
#pragma once
#include <windows.h>
#include <ole2.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <string>

class Glow {
public:
    explicit Glow(HWND app);
    ~Glow();
    Glow(const Glow&) = delete;
    Glow& operator=(const Glow&) = delete;
    void Look(ULONGLONG now);    // where is the button now? once in a while
    void Draw(float strength);   // 0..1; hidden while something covers the button (full screen, hidden taskbar)
    RECT at{};                   // the button on screen, empty = not found: then there is no light
private:
    bool Locate();
    bool Paint(SIZE size);
    Microsoft::WRL::ComPtr<IUIAutomation> automation;
    Microsoft::WRL::ComPtr<IUIAutomationElement> button;
    std::wstring id;             // "Appid: ...", the name Explorer gives to the program's button
    ULONGLONG nextFind = 0;
    HWND wnd = nullptr;
    HDC dc = nullptr; HBITMAP bitmap = nullptr; HGDIOBJ old = nullptr;
    SIZE painted{};
    int alpha = -1; POINT drawnAt{};
    bool shown = false;
};
