// Shared by the icon (tray.cpp) and its window (window.cpp).
#pragma once
#include "../common/common.h"

const wchar_t* T(const wchar_t* en, const wchar_t* it);   // English, or Italian when Windows is in Italian
std::wstring Send(const wchar_t* cmd);                    // to the agent; empty = it is not running
struct AgentState { bool up, paused, strict, debug; };
AgentState AskAgent();
bool AudioWanted();
void WantAudio(bool on);
bool DarkMenu();                                          // also makes menus follow the Windows theme
void PauseMenu(HWND wnd, POINT at);                       // choose the programs that pause StayBehind while open
void ShowAbout(HWND wnd);
const NOTIFYICONDATAW& Icon();                            // its picture and text of now
size_t Suggestions();                                     // programs worth letting through, not on the list yet

void OpenMainWindow();                                    // or brings the open one forward
void RefreshMainWindow();                                 // the state changed
HWND MainWindow();                                        // null = closed
