// What agent.log says, as events a person can read. Text and window in window.cpp, format checked in src/test.
#pragma once
#include "../common/common.h"

namespace fg {

struct LogEvent {
    enum Kind { Front, Behind, SentBack, Prompt, On, Off, Paused, Resumed, LetOn, LetOff } kind = Front;
    ULONGLONG first = 0, last = 0;     // FILETIME, local time as in the log
    unsigned count = 1;                // the same thing again within kSameTryMs is one event
    std::wstring exe, title;
    std::wstring why;                  // Front: the agent's reason; Behind, SentBack, Prompt: title of the window in use
    bool Try() const { return kind == Behind || kind == SentBack || kind == Prompt; }   // came by itself
};

bool ParseEvent(const std::wstring& line, LogEvent& e);   // false: a line that is not for people

class EventLog {
public:
    explicit EventLog(std::wstring file) : file_(std::move(file)) {}
    void Update();                     // reads what is new since the last call; everything the first time and after a rotation
    std::vector<LogEvent> events;      // oldest first
private:
    void Add(const std::wstring& path, ULONGLONG from);
    std::wstring file_;
    ULONGLONG read_ = 0;               // bytes of the current file already read
};

}  // namespace fg
