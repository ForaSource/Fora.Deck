#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <mutex>
#include <QFileInfo>
#include <QRegularExpression>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include "LaunchArguments.h"
#include "LinuxProcessor.h"

namespace {
bool process_disappeared(const std::error_code &error) {
    return error == std::errc::no_such_file_or_directory || error == std::errc::no_such_process;
}

std::string read_process_file(const std::filesystem::path &path, std::error_code &error) {
    error.clear();
    errno = 0;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = std::error_code(errno != 0 ? errno : EIO, std::generic_category());
        return {};
    }
    std::string contents{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (stream.bad()) {
        error = std::make_error_code(std::errc::io_error);
    }
    return contents;
}

std::string utf8_arguments(const std::wstring_view arguments) {
    std::string result;
    for (const auto character : arguments) {
        const auto code = static_cast<std::uint32_t>(character);
        if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
            throw std::invalid_argument("Invalid Unicode in application arguments");
        }
        if (code <= 0x7f) {
            result.push_back(static_cast<char>(code));
        } else if (code <= 0x7ff) {
            result.push_back(static_cast<char>(0xc0 | (code >> 6)));
            result.push_back(static_cast<char>(0x80 | (code & 0x3f)));
        } else if (code <= 0xffff) {
            result.push_back(static_cast<char>(0xe0 | (code >> 12)));
            result.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (code & 0x3f)));
        } else {
            result.push_back(static_cast<char>(0xf0 | (code >> 18)));
            result.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (code & 0x3f)));
        }
    }
    return result;
}

// Wait only for our own children: a global waitpid(-1) would reap Qt processes.
class ChildReaper {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::vector<pid_t> children;
    std::jthread worker;

public:
    ChildReaper()
        : worker([this](const std::stop_token stop_token) {
              std::unique_lock lock(mutex);
              while (!stop_token.stop_requested()) {
                  wake.wait(lock, stop_token, [this] { return !children.empty(); });
                  if (stop_token.stop_requested()) {
                      break;
                  }
                  std::erase_if(children, [](const pid_t process_id) {
                      pid_t result;
                      do {
                          result = waitpid(process_id, nullptr, WNOHANG);
                      } while (result == -1 && errno == EINTR);
                      return result == process_id || (result == -1 && errno == ECHILD);
                  });
                  wake.wait_for(lock, stop_token, std::chrono::milliseconds(250), [] { return false; });
              }
          }) {}

    std::unique_lock<std::mutex> prepare() {
        std::unique_lock lock(mutex);
        children.reserve(children.size() + 1);
        return lock;
    }

    void watch(const pid_t process_id) {
        children.push_back(process_id);
        wake.notify_all();
    }
};

class LaunchPipe {
public:
    int descriptors[2]{-1, -1};
    LaunchPipe() {
        if (pipe2(descriptors, O_CLOEXEC) == -1) {
            throw std::system_error(errno, std::generic_category(), "Cannot create application launch pipe");
        }
    }
    ~LaunchPipe() {
        for (const auto descriptor : descriptors) {
            if (descriptor != -1) {
                close(descriptor);
            }
        }
    }
};

} // namespace

QStringList foradeck::script_command(const QByteArray &prefix) {
    if (!prefix.startsWith("#!"))
        return {};
    const auto newline = prefix.indexOf('\n');
    if (newline < 0 && prefix.size() >= 4096)
        return {};
    const auto line = QString::fromLocal8Bit(prefix.left(newline)).trimmed().mid(2).trimmed();
    const auto end = line.indexOf(QRegularExpression("[ \\t]"));
    const auto program = line.left(end);
    if (program.isEmpty() || program.contains(QChar::Null))
        return {};
    QStringList command{program};
    if (end < 0)
        return command;
    // The kernel passes one argument after the interpreter. Only env -S splits it.
    const auto argument = line.mid(end).trimmed();
    if (QFileInfo(program).fileName() == "env" &&
        (argument.startsWith("-S") || argument.startsWith("--split-string="))) {
        try {
            for (const auto &part :
                 split_launch_arguments(argument.mid(argument.startsWith("-S") ? 2 : 15).toStdString()))
                command.append(QString::fromStdString(part));
        } catch (const std::invalid_argument &) {
            return {};
        }
    } else {
        command.append(argument);
    }
    return command;
}

std::optional<foradeck::process_identity> foradeck::read_process_identity(const std::uint32_t process_id,
                                                                          std::error_code &error) {
    const auto contents =
        read_process_file(std::filesystem::path("/proc") / std::to_string(process_id) / "stat", error);
    if (process_disappeared(error)) {
        error.clear();
        return std::nullopt;
    }
    if (error) {
        return std::nullopt;
    }
    // comm is enclosed in parentheses and may itself contain spaces, parentheses, and newlines.
    const auto name_end = contents.rfind(')');
    if (name_end == std::string::npos) {
        error = std::make_error_code(std::errc::io_error);
        return std::nullopt;
    }
    std::istringstream fields(contents.substr(name_end + 1));
    char state;
    std::string ignored;
    fields >> state;
    for (int field = 4; field < 22; ++field) {
        fields >> ignored;
    }
    process_identity identity{process_id, 0};
    if (!(fields >> identity.start_time) || identity.start_time == 0) {
        error = std::make_error_code(std::errc::io_error);
        return std::nullopt;
    }
    if (state == 'Z' || state == 'X' || state == 'x') {
        return std::nullopt;
    }
    return identity;
}

bool foradeck::is_process_alive(const process_identity &identity, std::error_code &error) {
    const auto current = read_process_identity(identity.pid, error);
    return current && current->start_time == identity.start_time;
}

foradeck::process_identity foradeck::launch_process(const std::filesystem::path &executable_path,
                                                    const std::wstring &arguments,
                                                    const std::filesystem::path &working_directory) {
    if (executable_path.native().find('\0') != std::string::npos ||
        working_directory.native().find('\0') != std::string::npos) {
        throw std::invalid_argument("Application paths contain a null character");
    }
    auto argument_strings = split_launch_arguments(utf8_arguments(arguments));
    argument_strings.insert(argument_strings.begin(), executable_path.native());
    std::vector<char *> argument_pointers;
    argument_pointers.reserve(argument_strings.size() + 1);
    for (auto &argument : argument_strings) {
        argument_pointers.push_back(argument.data());
    }
    argument_pointers.push_back(nullptr);
    // Perform all memory allocations and locking before fork.
    const auto *executable = executable_path.c_str();
    const auto *directory = working_directory.empty() ? nullptr : working_directory.c_str();
    auto *const *argv = argument_pointers.data();
    static ChildReaper reaper;
    LaunchPipe launch_pipe;
    auto reaper_lock = reaper.prepare();
    const auto process_id = fork();
    if (process_id == -1) {
        throw std::system_error(errno, std::generic_category(), "Cannot fork application process");
    }
    if (process_id == 0) {
        close(launch_pipe.descriptors[0]);
        if (directory == nullptr || chdir(directory) == 0) {
            execv(executable, argv);
        }
        const int launch_error = errno;
        const auto *bytes = reinterpret_cast<const char *>(&launch_error);
        std::size_t written = 0;
        while (written < sizeof(launch_error)) {
            const auto result = write(launch_pipe.descriptors[1], bytes + written, sizeof(launch_error) - written);
            if (result > 0) {
                written += static_cast<std::size_t>(result);
            } else if (result == 0 || errno != EINTR) {
                break;
            }
        }
        _exit(127);
    }
    reaper.watch(process_id);
    // Prevent the reaper from releasing the exited child's PID until starttime has been read.
    close(launch_pipe.descriptors[1]);
    launch_pipe.descriptors[1] = -1;
    int launch_error = 0;
    std::size_t received = 0;
    auto *bytes = reinterpret_cast<char *>(&launch_error);
    while (received < sizeof(launch_error)) {
        const auto result = read(launch_pipe.descriptors[0], bytes + received, sizeof(launch_error) - received);
        if (result > 0) {
            received += static_cast<std::size_t>(result);
        } else if (result == 0) {
            break;
        } else if (errno != EINTR) {
            throw std::system_error(errno, std::generic_category(), "Cannot read application launch result");
        }
    }
    if (received != 0) {
        throw std::system_error(received == sizeof(launch_error) ? launch_error : EIO, std::generic_category(),
                                "Application launch failed");
    }
    std::error_code error;
    const auto pid = static_cast<std::uint32_t>(process_id);
    return read_process_identity(pid, error).value_or(process_identity{pid, 0});
}
