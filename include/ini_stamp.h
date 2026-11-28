#pragma once
#include <filesystem>

// Last-write-time gate for periodic ini re-reads. GetPrivateProfile* opens and parses the file for every key, so the
// "re-read every N presents" polls only do that work when the file changed (or appeared or vanished). The first call
// always reports a change. One stamp per call site; the caller serializes calls (same thread or its own lock).
struct IniStamp
{
    std::filesystem::file_time_type time{};
    bool known = false;
    bool existed = false;

    bool Changed(const std::filesystem::path& file)
    {
        std::error_code ec;
        const bool exists = std::filesystem::exists(file, ec);
        const auto t = exists ? std::filesystem::last_write_time(file, ec) : std::filesystem::file_time_type{};
        if (ec) // unreadable stamp: read the ini as before
            return true;
        if (known && exists == existed && t == time)
            return false;
        known = true;
        existed = exists;
        time = t;
        return true;
    }
};
