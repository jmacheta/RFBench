// ChildProcess and Channel on Windows: CreateProcessW into a job that kills the program when this process ends, however it
// ends; the channel is a named pipe of one instance whose other end the program inherits.
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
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

namespace {

struct Started {
  DWORD pid;
  HANDLE process;
  HANDLE job;
};

// inherit: the handles the program gets, all inheritable; input, output and error are its standard handles.
Result<Started> spawn(std::filesystem::path const &program, std::vector<std::string> const &arguments,
                      std::vector<std::string> const &environment, std::vector<HANDLE> inherit, HANDLE input, HANDLE output,
                      HANDLE error) {
  std::wstring line;
  append_argument(line, program.native());
  for (std::string const &argument : arguments) {
    append_argument(line, win32::widen(argument));
  }
  std::wstring block = environment_block(environment);
  // only the listed handles: a program started on another thread must not get this one's channel
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  std::vector<char> storage(bytes);
  auto *const attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data()); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): the API's opaque buffer
  InitializeProcThreadAttributeList(attributes, 1, 0, &bytes);
  UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(), inherit.size() * sizeof(HANDLE), nullptr,
                            nullptr);
  HANDLE const job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = input;
  startup.StartupInfo.hStdOutput = output;
  startup.StartupInfo.hStdError = error;
  startup.lpAttributeList = attributes;
  PROCESS_INFORMATION started{};
  // suspended until it is in the job; its own process group is what CTRL_BREAK_EVENT addresses
  BOOL const created = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE,
                                      CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT |
                                          EXTENDED_STARTUPINFO_PRESENT,
                                      block.data(), nullptr, &startup.StartupInfo, &started);
  DWORD const failure = GetLastError();
  DeleteProcThreadAttributeList(attributes);
  if (created == FALSE) {
    CloseHandle(job);
    return win32::system_error("start " + program.string(), failure);
  }
  AssignProcessToJobObject(job, started.hProcess);
  ResumeThread(started.hThread);
  CloseHandle(started.hThread);
  return Started{.pid = started.dwProcessId, .process = started.hProcess, .job = job};
}

SECURITY_ATTRIBUTES inheritable() {
  return SECURITY_ATTRIBUTES{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
}

HANDLE open_null() {
  SECURITY_ATTRIBUTES inherit = inheritable();
  return CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
}

// One overlapped read or write that ends after `timeout` at the latest; the count, 0 on a timeout.
template <class Start> Result<std::size_t> transfer(HANDLE handle, std::chrono::milliseconds timeout, Start start) {
  HANDLE const done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  OVERLAPPED overlapped{};
  overlapped.hEvent = done;
  DWORD count = 0;
  DWORD failure = start(&overlapped) != FALSE ? ERROR_SUCCESS : GetLastError();
  if (failure == ERROR_SUCCESS || failure == ERROR_IO_PENDING) {
    DWORD const wait = timeout.count() >= INFINITE ? INFINITE : static_cast<DWORD>(timeout.count());
    if (WaitForSingleObject(done, wait) != WAIT_OBJECT_0) {
      CancelIoEx(handle, &overlapped); // it may still have moved bytes
    }
    failure = GetOverlappedResult(handle, &overlapped, &count, TRUE) != FALSE ? ERROR_SUCCESS : GetLastError();
  }
  CloseHandle(done);
  if (failure != ERROR_SUCCESS && failure != ERROR_OPERATION_ABORTED) {
    return std::unexpected{Error{.status = Status::disconnected, .message = "the channel was closed"}};
  }
  return count;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): arguments and environment are both string lists in the public signature; every caller names them
Result<ChildProcess> ChildProcess::start(std::filesystem::path const &program, std::vector<std::string> const &arguments,
                                         std::vector<std::string> const &environment) {
  HANDLE const null = open_null();
  if (null == INVALID_HANDLE_VALUE) {
    return win32::system_error("open NUL", GetLastError());
  }
  auto const started = spawn(program, arguments, environment, {null}, null, null, null);
  CloseHandle(null);
  if (!started.has_value()) {
    return std::unexpected{started.error()};
  }
  return ChildProcess{static_cast<int>(started->pid), started->process, started->job};
}

Result<Spawned> ChildProcess::start_with_channel(std::filesystem::path const &program, std::vector<std::string> arguments) {
  static std::atomic<unsigned> counter{0};
  std::wstring const name = L"\\\\.\\pipe\\rfbench-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                            std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++counter);
  constexpr DWORD buffer_bytes = 1U << 20U;
  HANDLE const server = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                         PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, buffer_bytes, buffer_bytes, 0, nullptr);
  if (server == INVALID_HANDLE_VALUE) {
    return win32::system_error("create a pipe", GetLastError());
  }
  Channel mine{reinterpret_cast<std::intptr_t>(server)}; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): a HANDLE kept as an integer
  SECURITY_ATTRIBUTES inherit = inheritable();
  HANDLE const client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &inherit, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
  if (client == INVALID_HANDLE_VALUE) {
    return win32::system_error("open the pipe", GetLastError());
  }
  Channel const theirs{reinterpret_cast<std::intptr_t>(client)}; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): closed here once the child has it
  arguments.push_back(std::to_string(reinterpret_cast<std::uintptr_t>(client))); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): the child inherits the value
  HANDLE const null = open_null();
  std::vector<HANDLE> handles{client, null};
  // this process's output and error, as inheritable copies; a process without them gives NUL
  std::array<HANDLE, 2> outputs{null, null};
  constexpr std::array<DWORD, 2> standard{STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    HANDLE copy = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), GetStdHandle(standard[i]), GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS) != FALSE) {
      outputs[i] = copy;
      handles.push_back(copy);
    }
  }
  auto const started = spawn(program, arguments, {}, handles, null, outputs[0], outputs[1]);
  for (HANDLE const output : outputs) {
    if (output != null) {
      CloseHandle(output);
    }
  }
  CloseHandle(null);
  if (!started.has_value()) {
    return std::unexpected{started.error()};
  }
  return Spawned{.process = ChildProcess{static_cast<int>(started->pid), started->process, started->job}, .channel = std::move(mine)};
}

Result<Channel> Channel::inherited(std::string_view argument) {
  std::uintptr_t value = 0;
  auto const parsed = std::from_chars(argument.data(), argument.data() + argument.size(), value);
  auto *const handle = reinterpret_cast<HANDLE>(value); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr): the inherited HANDLE's value
  if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() || GetFileType(handle) != FILE_TYPE_PIPE) {
    return std::unexpected{Error{.status = Status::failed, .message = "no channel " + std::string{argument}}};
  }
  SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0);
  return Channel{static_cast<std::intptr_t>(value)};
}

Channel::Channel(Channel &&other) noexcept : handle{std::exchange(other.handle, -1)} {}

Channel &Channel::operator=(Channel &&other) noexcept {
  std::swap(handle, other.handle);
  return *this;
}

Channel::~Channel() {
  if (handle != -1) {
    CloseHandle(reinterpret_cast<HANDLE>(handle)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr): a HANDLE kept as an integer
  }
}

Result<std::size_t> Channel::read_some(std::span<char> buffer, std::chrono::milliseconds timeout) {
  auto *const pipe = reinterpret_cast<HANDLE>(handle); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr): a HANDLE kept as an integer
  return transfer(pipe, timeout, [&](OVERLAPPED *overlapped) {
    return ReadFile(pipe, buffer.data(), static_cast<DWORD>(std::min<std::size_t>(buffer.size(), 1U << 30U)), nullptr, overlapped);
  });
}

Result<void> Channel::write_all(std::string_view data, std::chrono::milliseconds timeout) {
  auto *const pipe = reinterpret_cast<HANDLE>(handle); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr): a HANDLE kept as an integer
  while (!data.empty()) {
    // a timeout cancels the write, so the part is kept small enough to go through a full pipe in time
    auto const size = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1U << 20U));
    auto const count = transfer(pipe, timeout,
                                [&](OVERLAPPED *overlapped) { return WriteFile(pipe, data.data(), size, nullptr, overlapped); });
    if (!count.has_value()) {
      return std::unexpected{count.error()};
    }
    if (*count == 0) {
      return std::unexpected{Error{.status = Status::timeout, .message = "the other end does not read"}};
    }
    data.remove_prefix(*count);
  }
  return {};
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
