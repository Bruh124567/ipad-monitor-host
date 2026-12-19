#include "startup_internal.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using startup::Deadlines;
using startup::Status;

constexpr const wchar_t* kInstallFiles[] = {
  L"install-from-host.ps1", L"package-and-sign.ps1", L"IpadMonitorIdd.inf",
  L"build\\x64\\Release\\IpadMonitorIdd.dll"
};

// Keep checks active in Release builds, where assert() is disabled.
void require(bool passed, const char* expression, int line) {
  if (!passed) {
    throw std::runtime_error("startup_tests.cpp:" + std::to_string(line) + ": " + expression);
  }
}
#define CHECK(expression) require((expression), #expression, __LINE__)

struct TestDirectory {
  fs::path root;

  TestDirectory() {
    static unsigned serial = 0;
    root = fs::temp_directory_path() / (L"iPad host tests " + std::to_wstring(GetCurrentProcessId()) +
                                        L" " + std::to_wstring(GetTickCount64()) + L" " + std::to_wstring(++serial));
    CHECK(fs::create_directory(root));
  }
  TestDirectory(const TestDirectory&) = delete;
  TestDirectory& operator=(const TestDirectory&) = delete;
  ~TestDirectory() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }

  fs::path file(const fs::path& relative) const {
    const auto path = root / relative;
    fs::create_directories(path.parent_path());
    std::ofstream stream(path);
    CHECK(stream.good());
    return path;
  }
};

struct Attempt {
  fs::path exe;
  ULONGLONG start;
  Deadlines deadlines;
};

struct Scenario {
  TestDirectory dir;
  fs::path host = dir.root / L"build\\Release\\ipad_host.exe";
  bool installed = true;
  bool installedDuringPrompt = false;
  int failDetectionOn = 0;
  int detections = 0;
  bool installSucceeds = true;
  int installs = 0;
  ULONGLONG now = 100000;
  std::vector<Status> replies{Status::Ready};
  std::vector<Attempt> attempts;

  fs::path tool(const fs::path& config = L"Release") {
    return dir.file(fs::path(L"tools\\vdctl\\build") / config / L"vdctl.exe");
  }

  void installFiles(const fs::path& omit = {}) {
    for (const auto* file : kInstallFiles) {
      if (omit != file) dir.file(fs::path(L"driver") / file);
    }
  }

  StartupResult start(const std::string& answers = {}) {
    std::istringstream input(answers);
    const startup::Operations ops{
      [&](bool& present) -> DWORD {
        ++detections;
        if (detections == failDetectionOn) return ERROR_ACCESS_DENIED;
        present = installed || (detections > 1 && installedDuringPrompt);
        return ERROR_SUCCESS;
      },
      [&](const fs::path& exe, const fs::path& root, Deadlines deadlines) {
        CHECK(root == dir.root);
        CHECK(attempts.size() < 20);
        // Repeat the last response until startup finishes or its deadline expires.
        const auto status = replies.at(std::min(attempts.size(), replies.size() - 1));
        attempts.push_back({exe, now, deadlines});
        if (status == Status::TimedOut) now = deadlines.process;
        return status;
      },
      [&](const fs::path& exe, const fs::path& root) {
        CHECK(root == dir.root);
        CHECK(!attempts.empty() && attempts.front().exe == exe);
        ++installs;
        now += 45000;  // User interaction and signing must not consume the readiness budget.
        return installSucceeds;
      },
      [&] { return now; },
      [&](DWORD ms) { now += ms; }
    };
    return startup::check(host, input, ops);
  }
};

void discovery() {
  Scenario s;
  CHECK(s.start() == StartupResult::Error);
  CHECK(s.attempts.empty());
  // Add builds in reverse preference order. Every previously created copy stays in place.
  for (const auto* config : {L"", L"MinSizeRel", L"Debug", L"RelWithDebInfo", L"Release"}) {
    const auto expected = s.tool(config);
    s.host = s.dir.root / L"build" / config / L"ipad_host.exe";
    const auto previous = s.attempts.size();
    CHECK(s.start() == StartupResult::Ready);
    CHECK(s.attempts.size() == previous + 1);
    CHECK(s.attempts.back().exe == expected);
  }
  s.host = s.dir.root / L"BUILD\\debug\\ipad_host.exe";
  CHECK(s.start() == StartupResult::Ready);
  CHECK(s.attempts.back().exe == s.dir.root / L"tools\\vdctl\\build\\Release\\vdctl.exe");
  s.host = s.dir.root / L"other\\Release\\ipad_host.exe";
  CHECK(s.start() == StartupResult::Error);
  CHECK(s.attempts.size() == 6);

  Scenario broken;
  broken.tool(L"Debug");
  const auto release = broken.tool();
  broken.replies = {Status::Failed, Status::Ready};
  CHECK(broken.start() == StartupResult::Error);
  CHECK(broken.attempts.size() == 1 && broken.attempts.front().exe == release);
}

void parser() {
  using startup::parseStatus;
  CHECK(parseStatus(0, "adapter ready: yes\r\nvirtual monitor: none\r\n") == Status::Ready);
  CHECK(parseStatus(0, "adapter ready: yes\nvirtual monitor: 1920x1080 @ 60 Hz\n") == Status::Ready);
  CHECK(parseStatus(0, "adapter ready: no\r\nvirtual monitor: none\r\n") == Status::NotReady);
  CHECK(parseStatus(1, "adapter ready: yes\n") == Status::Failed);
  CHECK(parseStatus(0, "") == Status::Failed);
  CHECK(parseStatus(0, "adapter ready: yesterday\n") == Status::Failed);
  CHECK(parseStatus(0, "unexpected\nadapter ready: yes\n") == Status::Failed);

  const std::string open = "Can't open the driver (is it installed and running?). Win32 error ";
  CHECK(parseStatus(1, open + "259\r\n") == Status::CannotOpen);
  CHECK(parseStatus(1, open + "50\n") == Status::CannotOpen);
  CHECK(parseStatus(1, open + "5\n  Try an administrator prompt.\n") == Status::Failed);
  CHECK(parseStatus(1, open + "740") == Status::Failed);
  CHECK(parseStatus(1, open + "1314") == Status::Failed);
  CHECK(parseStatus(1, open + "5abc") == Status::Failed);
  CHECK(parseStatus(2, open + "259") == Status::Failed);
  CHECK(parseStatus(1, "DeviceIoControl failed (Win32 error 21)\r\n") == Status::ControlFailed);
  CHECK(parseStatus(1, "DeviceIoControl failed (Win32 error 5)\n") == Status::Failed);
}

void setup() {
  Scenario missing;
  missing.installed = false;
  CHECK(missing.start("I\n") == StartupResult::Error);
  CHECK(missing.attempts.empty() && missing.installs == 0);

  for (const auto failure : {Status::Failed, Status::TimedOut, Status::ControlFailed}) {
    Scenario invalid;
    invalid.installed = false;
    invalid.tool();
    invalid.replies = {failure};
    CHECK(invalid.start("I\n") == StartupResult::Error);
    CHECK(invalid.detections == 1 && invalid.installs == 0);
  }

  for (const auto* answer : {"q\n", "invalid\nQ\n", ""}) {
    Scenario quit;
    quit.installed = false;
    quit.tool();
    quit.replies = {Status::CannotOpen};
    CHECK(quit.start(answer) == StartupResult::Quit);
    CHECK(quit.detections == 1 && quit.installs == 0);
  }

  for (int failOn : {1, 2}) {
    Scenario error;
    error.installed = false;
    error.failDetectionOn = failOn;
    error.tool();
    error.installFiles();
    error.replies = {Status::CannotOpen};
    CHECK(error.start("I\n") == StartupResult::Error);
    CHECK(error.detections == failOn && error.installs == 0);
    CHECK(error.attempts.size() == static_cast<size_t>(failOn - 1));
  }

  for (const auto* missingFile : kInstallFiles) {
    Scenario incomplete;
    incomplete.installed = false;
    incomplete.tool();
    incomplete.installFiles(missingFile);
    incomplete.replies = {Status::CannotOpen};
    CHECK(incomplete.start("I\n") == StartupResult::Error);
    CHECK(incomplete.detections == 2 && incomplete.installs == 0);
  }

  Scenario concurrent;
  concurrent.installed = false;
  concurrent.installedDuringPrompt = true;
  concurrent.tool();
  concurrent.replies = {Status::CannotOpen, Status::Ready};
  CHECK(concurrent.start("I\n") == StartupResult::Ready);
  CHECK(concurrent.detections == 2 && concurrent.installs == 0);

  Scenario failed;
  failed.installed = false;
  failed.tool();
  failed.installFiles();
  failed.installSucceeds = false;
  failed.replies = {Status::CannotOpen, Status::Ready};
  CHECK(failed.start("I\n") == StartupResult::Error);
  CHECK(failed.installs == 1 && failed.attempts.size() == 1);

  Scenario success;
  success.installed = false;
  const auto selected = success.tool(L"Debug");
  success.installFiles();
  success.replies = {Status::CannotOpen, Status::NotReady, Status::Ready};
  CHECK(success.start("\ninvalid\ni\n") == StartupResult::Ready);
  CHECK(success.installs == 1 && success.attempts.size() == 3);
  for (const auto& attempt : success.attempts) CHECK(attempt.exe == selected);
  CHECK(success.attempts[0].deadlines.overall == success.attempts[0].start + 3000);
  CHECK(success.attempts[1].deadlines.overall == success.attempts[1].start + 10000);
  CHECK(success.attempts[2].start == success.attempts[1].start + 1000);
}

void readiness() {
  Scenario delayed;
  delayed.tool();
  delayed.replies = {Status::CannotOpen, Status::ControlFailed, Status::NotReady, Status::Ready};
  const auto start = delayed.now;
  CHECK(delayed.start("I\n") == StartupResult::Ready);
  CHECK(delayed.detections == 1 && delayed.installs == 0);
  CHECK(delayed.attempts.size() == 4 && delayed.now == start + 3000);
  for (size_t i = 0; i < delayed.attempts.size(); ++i) {
    CHECK(delayed.attempts[i].start == start + i * 1000);
  }

  Scenario unavailable;
  unavailable.tool();
  unavailable.replies = {Status::NotReady};
  const auto before = unavailable.now;
  CHECK(unavailable.start() == StartupResult::Error);
  CHECK(unavailable.attempts.size() == 10 && unavailable.now == before + 10000);
  CHECK(unavailable.installs == 0);

  Scenario hung;
  hung.tool();
  hung.replies = {Status::TimedOut};
  const auto deadline = hung.now + 10000;
  CHECK(hung.start() == StartupResult::Error);
  CHECK(hung.attempts.size() == 4 && hung.now == deadline);
  for (const auto& attempt : hung.attempts) {
    CHECK(attempt.deadlines.overall == deadline);
    CHECK(attempt.deadlines.process == std::min(attempt.start + 3000, deadline));
  }
  CHECK(hung.attempts.back().start == deadline - 1000);
}

// The process test launches a private copy of this executable with the single argument "status".
int fakeStatus() {
  const auto mode = fs::current_path().filename();
  if (mode == L"open") {
    std::fprintf(stderr, "Can't open the driver (is it installed and running?). Win32 error 259\n");
    return 1;
  }
  if (mode == L"hang") Sleep(10000);
  if (mode != L"ready") return 2;
  std::printf("adapter ready: yes\nvirtual monitor: none\n");
  return 0;
}

void process() {
  TestDirectory dir;
  const auto exe = dir.root / L"fake vdctl.exe";
  fs::copy_file(startup::hostExecutable(), exe);
  auto probe = [&](const wchar_t* mode, DWORD timeout) {
    const auto cwd = dir.root / mode;
    fs::create_directory(cwd);
    const auto start = GetTickCount64();
    return startup::runStatus(exe, cwd, {start + timeout, start + 5000});
  };
  CHECK(probe(L"ready", 3000) == Status::Ready);
  CHECK(probe(L"open", 3000) == Status::CannotOpen);
  CHECK(probe(L"hang", 500) == Status::TimedOut);
  CHECK(fs::remove(exe));
  CHECK(probe(L"missing", 3000) == Status::Failed);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string_view group = argv[1];
  try {
    if (group == "status") return fakeStatus();
    if (group == "discovery") discovery();
    else if (group == "parser") parser();
    else if (group == "setup") setup();
    else if (group == "readiness") readiness();
    else if (group == "process") process();
    else return 2;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "\nFAILED %s: %s\n", argv[1], error.what());
    return 1;
  }
  std::printf("\nPASS %s\n", argv[1]);
  return 0;
}
