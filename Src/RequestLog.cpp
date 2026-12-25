#include "RequestLog.h"

#include <deque>

namespace {
    constexpr size_t c_Capacity = 500;

    std::mutex g_Mutex;
    std::deque<McpActivityEntry> g_Entries;
    uint64_t g_NextId = 1;
    uint64_t g_TotalRequests = 0;
    uint64_t g_TotalToolCalls = 0;
    uint64_t g_TotalErrors = 0;
    uint64_t g_Dropped = 0;
}

namespace RequestLog {
    void Record(McpActivityEntry p_Entry) {
        std::lock_guard s_Lock(g_Mutex);
        p_Entry.Id = g_NextId++;
        ++g_TotalRequests;
        if (!p_Entry.ToolName.empty()) {
            ++g_TotalToolCalls;
        }
        if (p_Entry.IsError || p_Entry.HttpStatus >= 400) {
            ++g_TotalErrors;
        }
        if (g_Entries.size() >= c_Capacity) {
            g_Entries.pop_front();
            ++g_Dropped;
        }
        g_Entries.push_back(std::move(p_Entry));
    }

    std::vector<McpActivityEntry> Snapshot() {
        std::lock_guard s_Lock(g_Mutex);
        return std::vector<McpActivityEntry>(g_Entries.begin(), g_Entries.end());
    }

    void Clear() {
        std::lock_guard s_Lock(g_Mutex);
        g_Entries.clear();
        g_Dropped = 0;
    }

    uint64_t TotalRequests() {
        std::lock_guard s_Lock(g_Mutex);
        return g_TotalRequests;
    }

    uint64_t TotalToolCalls() {
        std::lock_guard s_Lock(g_Mutex);
        return g_TotalToolCalls;
    }

    uint64_t TotalErrors() {
        std::lock_guard s_Lock(g_Mutex);
        return g_TotalErrors;
    }

    uint64_t Dropped() {
        std::lock_guard s_Lock(g_Mutex);
        return g_Dropped;
    }

    size_t Capacity() {
        return c_Capacity;
    }
}
