// ChildProcess on Windows: CreateProcessW into a job that kills the program when this process ends, however it ends.
#include <algorithm>
#include <cwctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

#include "rfbench/transport/process.hpp"
#include "win32_io.hpp"

namespace rfbench::transport {

namespace {

// One argument as the C runtime of the program splits its command line: quoted, with the backslashes before a quote
// doubled and the quote escaped.
void append_argument(std::wstring &line, std::wstring_view argument) {
  if (!line.empty()) {
    line += L' ';
  }
  line += L'"';
  std::size_t backslashes = 0;
  for (wchar_t const character : argument) {
    if (character == L'"') {
      line.append(backslashes + 1, L'\\');
    }
    backslashes = character == L'\\' ? backslashes + 1 : 0;
    line += character;
  }
  line.append(backslashes, L'\\');
  line += L'"';
}

// The environment block of the new program: the given variables, then this process's that they do not set.
std::wstring environment_block(std::vector<std::string> const &environment) {
  std::vector<std::wstring> set;
  set.reserve(environment.size());
  std::wstring block;
  for (std::string const &variable : environment) {
    set.push_back(win32::widen(variable));
    block += set.back();
    block += L'\0';
  }
  wchar_t *const inherited = GetEnvironmentStringsW();
  for (wchar_t const *entry = inherited; entry != nullptr && *entry != L'\0'; entry += std::wstring_view{entry}.size() + 1) {
    std::wstring_view const variable{entry};
    std::wstring_view const name = variable.substr(0, variable.find(L'=', 1)); // "=C:=..." entries start with '='
    if (std::ranges::none_of(set, [&](std::wstring const &given) {
          return given.size() > name.size() && given[name.size()] == L'=' &&
                 std::ranges::equal(name, std::wstring_view{given}.substr(0, name.size()),
                                    [](wchar_t a, wchar_t b) { return std::towupper(a) == std::towupper(b); });
        })) {
      block += variable;
      block += L'\0';
    }
  }
  FreeEnvironmentStringsW(inherited);
  block += L'\0';
  return block;
}

} // namespace

ChildProcess::ChildProcess(int pid, void *process, void *job) noexcept : pid{pid}, process{process}, job{job} {}

ChildProcess::ChildProcess(ChildProcess &&other) noexcept
    : pid{std::exchange(other.pid, 0)}, process{std::exchange(other.process, nullptr)}, job{std::exchange(other.job, nullptr)} {}

ChildProcess &ChildProcess::operator=(ChildProcess &&other) noexcept {
  if (this != &other) {
    stop();
    pid = std::exchange(other.pid, 0);
    process = std::exchange(other.process, nullptr);
    job = std::exchange(other.job, nullptr);
  }
  return *this;
}

ChildProcess::~ChildProcess() { stop(); }

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): arguments and environment are both string lists in the public signature; every caller names them
Result<ChildProcess> ChildProcess::start(std::filesystem::path const &program, std::vector<std::string> const &arguments,
                                         std::vector<std::string> const &environment) {
  std::wstring line;
  append_argument(line, program.native());
  for (std::string const &argument : arguments) {
    append_argument(line, win32::widen(argument));
  }
  std::wstring block = environment_block(environment);
  SECURITY_ATTRIBUTES inherit{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
  HANDLE const null = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
  if (null == INVALID_HANDLE_VALUE) {
    return win32::system_error("open NUL", GetLastError());
  }
  HANDLE const job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = null;
  startup.hStdOutput = null;
  startup.hStdError = null;
  PROCESS_INFORMATION started{};
  // suspended until it is in the job; its own process group is what CTRL_BREAK_EVENT addresses
  BOOL const created = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE,
                                      CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT, block.data(), nullptr,
                                      &startup, &started);
  DWORD const failure = GetLastError();
  CloseHandle(null);
  if (created == FALSE) {
    CloseHandle(job);
    return win32::system_error("start " + program.string(), failure);
  }
  AssignProcessToJobObject(job, started.hProcess);
  ResumeThread(started.hThread);
  CloseHandle(started.hThread);
  return ChildProcess{static_cast<int>(started.dwProcessId), started.hProcess, job};
}

bool ChildProcess::is_running() {
  if (process != nullptr && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
    CloseHandle(std::exchange(process, nullptr));
    CloseHandle(std::exchange(job, nullptr));
    pid = 0;
  }
  return process != nullptr;
}

void ChildProcess::stop(std::chrono::milliseconds grace) {
  if (!is_running()) {
    return;
  }
  // a program without this process's console does not get the event and is terminated when the grace time is over
  GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, static_cast<DWORD>(pid));
  if (WaitForSingleObject(process, static_cast<DWORD>(grace.count())) != WAIT_OBJECT_0) {
    TerminateProcess(process, 1);
    WaitForSingleObject(process, INFINITE);
  }
  std::ignore = is_running();
}

} // namespace rfbench::transport
