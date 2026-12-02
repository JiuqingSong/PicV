#include "timeline.h"

#include <windows.h>

#include <cstdio>
#include <mutex>
#include <vector>

namespace picv::timeline {
namespace {

struct Entry {
    const wchar_t* name;
    double ms;
};

std::mutex g_mutex;
std::vector<Entry> g_entries;

ULONGLONG ToU64(const FILETIME& ft) {
    return (ULONGLONG(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

ULONGLONG ProcessStart() {
    static const ULONGLONG start = [] {
        FILETIME created{}, exited{}, kernel{}, user{};
        GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
        return ToU64(created);
    }();
    return start;
}

double NowMs() {
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    return double(LONGLONG(ToU64(now) - ProcessStart())) / 10000.0;
}

}  // namespace

void Mark(const wchar_t* name) {
    double ms = NowMs();
    std::lock_guard lock(g_mutex);
    g_entries.push_back({name, ms});
}

std::wstring Report() {
    std::lock_guard lock(g_mutex);
    std::wstring out;
    wchar_t line[160];
    for (const auto& e : g_entries) {
        swprintf_s(line, L"%8.1f ms  %s\n", e.ms, e.name);
        out += line;
    }
    return out;
}

}  // namespace picv::timeline
