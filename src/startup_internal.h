#pragma once

#include "startup.h"

#include <windows.h>

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <string_view>

namespace startup {

enum class Status { Ready, NotReady, CannotOpen, ControlFailed, TimedOut, Failed };

// Absolute tick counts in milliseconds. Process cleanup can use the remaining overall budget.
struct Deadlines {
  ULONGLONG process;
  ULONGLONG overall;
};

// Tests replace the operations that depend on the machine, privileges or wall-clock time.
struct Operations {
  std::function<DWORD(bool&)> detectDriver;
  std::function<Status(const std::filesystem::path&, const std::filesystem::path&, Deadlines)> runStatus;
  std::function<bool(const std::filesystem::path&, const std::filesystem::path&)> installDriver;
  std::function<ULONGLONG()> now;
  std::function<void(DWORD)> sleep;
};

std::filesystem::path hostExecutable();
Status parseStatus(DWORD exitCode, std::string_view output);
Status runStatus(const std::filesystem::path& exe, const std::filesystem::path& root, Deadlines deadlines);
StartupResult check(const std::filesystem::path& host, std::istream& input, const Operations& ops);

}  // namespace startup
