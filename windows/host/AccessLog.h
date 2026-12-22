#pragma once
#include <string>
#include <utility>
#include <vector>

namespace tv::accesslog {

// Append-only record of who reached this host and when: sign-ins that worked
// or failed, remote sessions starting and ending, and password changes.
// One event per line, e.g.:
//   2026-12-19T21:30:05+09:00 login-ok peer=100.64.0.9
// It never holds a password, a session token, anything typed or shown, or a
// file name. Mirrors CokacRemote's macOS access log.
//
// The file is %LOCALAPPDATA%\TailRemote\access.log
// (TAILREMOTE_ACCESS_LOG_PATH overrides it). Nothing is ever deleted: past
// 1 MB the file is set aside as access.log.<timestamp> and a new one starts.
// Events an unauthenticated caller can cause at will go through
// recordRepeating, which writes the first at once and then at most one
// summary line per minute (repeated=<count> within=60s).

using Fields = std::vector<std::pair<std::string, std::string>>;

std::wstring path();
void record(const std::string& event, Fields fields = {});
void recordRepeating(const std::string& event, Fields fields = {});
// Newest `count` lines across the log and its archives, oldest first.
std::vector<std::string> tail(size_t count);

} // namespace tv::accesslog
