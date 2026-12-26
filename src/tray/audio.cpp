// Who is playing sound: Windows' audio sessions give the process, its window gives the taskbar button.
// Limits: a browser's window, not its tab; Store apps hosted by ApplicationFrameHost have no window of their own and
// stay uncoloured; an app that shows its own progress on the button loses it while it plays.
#include "../common/common.h"
#include "audio.h"
#include "glow.h"
#include <tlhelp32.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
using Microsoft::WRL::ComPtr;

// shortcut: looks once a second while the option is on (sessions raise events, but none says "silent but still open")
static const DWORD kLookMs = 1000;
static const DWORD kDrawMs = 33;          // the light follows the volume, only while something plays
// chosen on a recording of real music (lab/exp10-audio, "trace"): its level moves little, 0.3 to 0.5
static const float kSoft = 0.12f;         // part of the way to the new volume done at each draw: smaller = softer
static const float kForget = 0.01f;       // the loudest and quietest moments come closer at each draw (half in about 2 s)
static const float kFlat = 0.1f;          // a smaller swing than this part of the loudest does not fill the whole pulse
static const float kDimmest = 0.12f;      // light left in the quiet moments
static const int kSteps = 20;             // lengths of the line: the real volume, once per look
static const ULONGLONG kQuietMs = 3000;   // silence before the colour goes: a pause between two songs keeps it
static const float kSilence = 0.001f;     // peak, 0..1
static const DWORD kStopCapMs = 2000;     // the thread ends; hung guard only
static const TBPFLAG kColour = TBPF_PAUSED;   // yellow

static HANDLE g_thread, g_stop;

struct Proc { DWORD parent; std::wstring exe; };
typedef std::map<DWORD, Proc> Procs;
struct Sound { DWORD pid; ComPtr<IAudioMeterInformation> meter; float master; };   // master: volume of its output, 0..1
struct Line {
    std::vector<Sound> sounds;
    ULONGLONG heard = 0;   // last time
    float aim = 0, level = 0, top = 0, bottom = 0;   // the volume made soft, and its recent limits
    float sum = 0; int count = 0, step = 0;          // the real volume since the last look, and the line it gave
    std::unique_ptr<Glow> glow;
};
typedef std::map<HWND, Line> Coloured;

static Procs Processes()
{
    Procs r;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return r;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) r[pe.th32ProcessID] = { pe.th32ParentProcessID, pe.szExeFile };
    CloseHandle(s);
    return r;
}

struct Find { DWORD pid; const Coloured* coloured; HWND wnd; };
static BOOL CALLBACK OnWindow(HWND h, LPARAM lp)   // the window already coloured, else the first with a taskbar button
{
    auto& f = *reinterpret_cast<Find*>(lp);
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != f.pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER) || (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) ||
        !GetWindowTextLengthW(h)) return TRUE;
    if (f.coloured->count(h)) { f.wnd = h; return FALSE; }
    if (!f.wnd) f.wnd = h;
    return TRUE;
}

// sound often comes from a helper without windows (browsers): up its parents, while they are the same program
static HWND WindowOf(DWORD pid, const Procs& procs, const Coloured& coloured)
{
    auto it = procs.find(pid);
    if (it == procs.end()) return nullptr;
    const std::wstring exe = it->second.exe;
    // at most one step per process: a reused id can make the parents a circle
    for (size_t n = 0; n < procs.size() && it != procs.end() && it->second.exe == exe; ++n, it = procs.find(it->second.parent)) {
        Find f{ it->first, &coloured, nullptr };
        EnumWindows(OnWindow, reinterpret_cast<LPARAM>(&f));
        if (f.wnd) return f.wnd;
    }
    return nullptr;
}

static float Peak(const ComPtr<IAudioMeterInformation>& m) { float p = 0; return SUCCEEDED(m->GetPeakValue(&p)) ? p : 0; }

static std::vector<Sound> Playing(IMMDeviceEnumerator* devices)   // open sounds on every output, silent ones too
{
    std::vector<Sound> r;
    ComPtr<IMMDeviceCollection> list; UINT n = 0;
    if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list)) || FAILED(list->GetCount(&n))) return r;
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> d; ComPtr<IAudioSessionManager2> m; ComPtr<IAudioSessionEnumerator> e; int count = 0;
        if (FAILED(list->Item(i, &d)) ||
            FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(m.GetAddressOf()))) ||
            FAILED(m->GetSessionEnumerator(&e)) || FAILED(e->GetCount(&count))) continue;
        ComPtr<IAudioEndpointVolume> volume; float master = 1; BOOL mute = FALSE;
        if (SUCCEEDED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(volume.GetAddressOf()))) &&
            SUCCEEDED(volume->GetMasterVolumeLevelScalar(&master)) && SUCCEEDED(volume->GetMute(&mute)) && mute) master = 0;
        for (int k = 0; k < count; ++k) {
            ComPtr<IAudioSessionControl> c; ComPtr<IAudioSessionControl2> c2; ComPtr<IAudioMeterInformation> meter;
            AudioSessionState state; DWORD pid = 0;
            if (SUCCEEDED(e->GetSession(k, &c)) && SUCCEEDED(c.As(&c2)) && SUCCEEDED(c.As(&meter)) && SUCCEEDED(c->GetState(&state)) &&
                state == AudioSessionStateActive && c2->IsSystemSoundsSession() != S_OK && SUCCEEDED(c2->GetProcessId(&pid))) r.push_back({ pid, meter, master });
        }
    }
    return r;
}

static float Pulse(Line& l, float peak)   // strength of the light, once per draw
{
    l.aim += (peak - l.aim) * kSoft;
    l.level += (l.aim - l.level) * kSoft;   // twice: it also starts softly
    l.top = (std::max)(l.level, l.top + (l.level - l.top) * kForget);
    l.bottom = (std::min)(l.level, l.bottom + (l.level - l.bottom) * kForget);
    const float swing = (std::max)(l.top - l.bottom, l.top * kFlat);   // whatever the volume, the pulse is full
    return kDimmest + (1 - kDimmest) * (swing > 0 ? (l.level - l.bottom) / swing : 0);
}

static bool Animations()   // Windows' own "animation effects" switch
{
    BOOL on = TRUE;
    return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) || on;
}

// false = stop. Messages are served meanwhile: COM gives this thread a hidden window, and broadcasts wait for it
static bool Wait(DWORD ms)
{
    for (const ULONGLONG end = GetTickCount64() + ms;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= end) return true;
        if (MsgWaitForMultipleObjects(1, &g_stop, FALSE, static_cast<DWORD>(end - now), QS_ALLINPUT) == WAIT_OBJECT_0) return false;
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    }
}

static DWORD WINAPI Look(void* param)
{
    const auto off = reinterpret_cast<bool (*)()>(param);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    {
        ComPtr<IMMDeviceEnumerator> devices; ComPtr<ITaskbarList3> bar;
        Coloured coloured;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) &&
            SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&bar))) && SUCCEEDED(bar->HrInit())) {
            ULONGLONG look = 0;   // when to search again; in between only the levels are read
            bool rest = false, moving = false;
            do {
                const ULONGLONG now = GetTickCount64();
                if (now >= look) {
                    look = now + kLookMs;
                    rest = off();
                    moving = Animations();
                    const std::vector<Sound> sounds = rest ? std::vector<Sound>() : Playing(devices.Get());
                    std::vector<bool> loud;
                    for (const Sound& s : sounds) loud.push_back(Peak(s.meter) >= kSilence);
                    if (std::count(loud.begin(), loud.end(), true)) {
                        const Procs procs = Processes();
                        for (auto& [w, line] : coloured) line.sounds.clear();
                        for (size_t i = 0; i < sounds.size(); ++i) {
                            HWND w = WindowOf(sounds[i].pid, procs, coloured);
                            if (!w || (!loud[i] && !coloured.count(w))) continue;
                            if (!coloured.count(w)) {
                                coloured[w].heard = now; coloured[w].glow = std::make_unique<Glow>(w);
                                bar->SetProgressState(w, kColour);
                            }
                            coloured[w].sounds.push_back(sounds[i]);
                        }
                    }
                    if (!rest) for (auto& [w, line] : coloured) {
                        line.glow->Look(now);
                        const float volume = line.count ? line.sum / line.count : 0;
                        const int step = moving ? std::clamp(static_cast<int>(std::lround(volume * kSteps)), 1, kSteps) : kSteps;
                        if (step != line.step) { line.step = step; bar->SetProgressValue(w, step, kSteps); }
                        line.sum = 0; line.count = 0;
                    }
                }
                for (auto it = coloured.begin(); it != coloured.end();) {
                    Line& line = it->second;
                    float peak = 0, real = 0;
                    for (const Sound& s : line.sounds) { const float p = Peak(s.meter); peak = (std::max)(peak, p); real = (std::max)(real, p * s.master); }
                    line.sum += real; ++line.count;
                    if (peak >= kSilence) line.heard = now;
                    if (rest || now - line.heard >= kQuietMs) { bar->SetProgressState(it->first, TBPF_NOPROGRESS); it = coloured.erase(it); continue; }
                    const float pulse = Pulse(line, peak);
                    line.glow->Draw(moving ? pulse : 1);
                    ++it;
                }
            } while (Wait(coloured.empty() || !moving ? kLookMs : kDrawMs));
            for (auto& [w, line] : coloured) bar->SetProgressState(w, TBPF_NOPROGRESS);
        }
    }
    CoUninitialize();
    return 0;
}

void AudioStart(bool (*off)())
{
    if (g_thread) return;
    if (!g_stop) g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) return;
    ResetEvent(g_stop);
    g_thread = CreateThread(nullptr, 0, Look, reinterpret_cast<void*>(off), 0, nullptr);
}

void AudioStop()
{
    if (!g_thread) return;
    SetEvent(g_stop);
    // still busy after the cap: it stays "running", so a new start cannot make a second one
    if (WaitForSingleObject(g_thread, kStopCapMs) != WAIT_OBJECT_0) return;
    CloseHandle(g_thread); g_thread = nullptr;
}
