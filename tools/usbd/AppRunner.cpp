// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "AppRunner.h"

#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace apprunner {

std::string checkedArguments(const std::string &line)
{
    std::istringstream in(line);
    std::string word, out;
    if (!(in >> word) || word != "start")
        return std::string();
    for (int i = 0; i < 8; ++i) {
        if (!(in >> word) || word.empty() || word.size() > 4)
            return std::string();
        for (char c : word)
            if (!std::isdigit(static_cast<unsigned char>(c)))
                return std::string();
        out += word + " ";
    }
    if (!(in >> word) || word.size() > 200)
        return std::string();
    int slashes = 0;
    for (char c : word) {
        if (c == '/')
            ++slashes;
        else if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_')
            return std::string();
    }
    if (slashes != 1 || word.front() == '/' || word.back() == '/')
        return std::string();
    out += word;
    if (in >> word)
        return std::string();
    return out;
}

namespace {

volatile sig_atomic_t g_superseded = 0;
void onSupersede(int)
{
    g_superseded = 1;
}

// The first line, byte by byte: what follows it is for AppStream.
std::string firstLine(int fd)
{
    std::string line;
    char c;
    while (line.size() < 400) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 5000) <= 0)
            return std::string();
        const ssize_t n = ::read(fd, &c, 1);
        if (n <= 0)
            return std::string();
        if (c == '\n')
            return line;
        line.push_back(c);
    }
    return std::string();
}

// Runs a command in the Android container with these as its input and output.
int inAndroid(const std::string &attach, const std::string &command, int in, int out)
{
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(in, 0);
        ::dup2(out, 1);
        ::execl(attach.c_str(), attach.c_str(), "/system/bin/sh", "-c", command.c_str(), static_cast<char *>(nullptr));
        ::_exit(127);
    }
    int status = 0;
    while (pid > 0 && ::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return pid > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void say(int client, const std::string &text) // as one of AppStream's records
{
    const size_t n = text.size();
    std::string r{4, char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
    r += text;
    if (::send(client, r.data(), r.size(), MSG_NOSIGNAL) < 0) {
        // It has gone; so are we, soon.
    }
}

// Returns the app's package if it was started.
std::string run(int client, const std::string &dex, const std::string &attach)
{
    const std::string args = checkedArguments(firstLine(client));
    if (args.empty()) {
        say(client, "bad request");
        return std::string();
    }
    const int file = ::open(dex.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        say(client, "the program for Android apps is missing: " + dex);
        return std::string();
    }
    // A folder only root can write to, since the program starts as root there.
    const std::string dir = "/data/local/coachman-" + std::to_string(::getpid());
    const int copied = inAndroid(attach, "umask 022; rm -rf /data/local/coachman-*; mkdir " + dir + " && cat > " + dir
                                 + "/appstream.dex && chmod 444 " + dir + "/appstream.dex", file, 2);
    ::close(file);
    if (copied != 0) {
        say(client, "Android support is not running");
        return std::string();
    }
    // Android's programs need the environment that its own init gives them.
    inAndroid(attach,
              "for v in $(tr '\\0' '\\n' < /proc/$(pidof zygote64)/environ | grep -E "
              "'^(ANDROID_|BOOTCLASSPATH=|DEX2OATBOOTCLASSPATH=|SYSTEMSERVERCLASSPATH=|STANDALONE_)'); do export \"$v\"; done; "
              "export PATH=/system/bin CLASSPATH=" + dir + "/appstream.dex; app_process " + dir + " AppStream " + args
              + "; rm -rf " + dir,
              client, client);
    const size_t package = args.rfind(' ') + 1;
    return args.substr(package, args.find('/') - package);
}

void closeApp(const std::string &package, const std::string &attach, int afterSeconds)
{
    for (int i = 0; i < afterSeconds && !g_superseded; ++i)
        ::sleep(1); // the signal ends it early
    if (g_superseded)
        return;
    const int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    inAndroid(attach, "dumpsys activity activities | grep ResumedActivity | grep -q ' " + package
              + "/' || am force-stop " + package, null, null);
    ::close(null);
}

} // namespace

void supersede(pid_t pid)
{
    ::kill(pid, SIGUSR1);
}

pid_t serve(int client, const std::string &dex, const std::string &attach, int closeAfterSeconds)
{
    std::signal(SIGUSR1, onSupersede); // before the fork, so that it can never kill the child
    const pid_t pid = ::fork();
    if (pid != 0)
        return pid;
    std::signal(SIGTERM, SIG_DFL);
    std::signal(SIGINT, SIG_DFL);
    std::signal(SIGPIPE, SIG_DFL);
    const std::string package = run(client, dex, attach);
    ::shutdown(client, SHUT_RDWR);
    ::close(client);
    if (!package.empty())
        closeApp(package, attach, closeAfterSeconds);
    ::_exit(0);
}

} // namespace apprunner
