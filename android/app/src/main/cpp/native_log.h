#pragma once

#include <android/log.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>

#define LOG_TAG "AlphaGBA-Native"

namespace {

constexpr size_t kMaxLogLines = 10000;
constexpr size_t kMaxLogFileBytes = 10 * 1024 * 1024;
std::mutex g_logMutex;
std::deque<std::string> g_logLines;
std::string g_logFilePath;
FILE* g_logFile = nullptr;
int g_logFd = -1;
bool g_crashHandlerInstalled = false;
struct sigaction g_oldSigSegv{};
struct sigaction g_oldSigAbrt{};
struct sigaction g_oldSigBus{};
struct sigaction g_oldSigFpe{};

void crashSignalHandler(int sig, siginfo_t* info, void* ucontext) {
    if (g_logFd >= 0) {
        const char* name = "UNKNOWN";
        if (sig == SIGSEGV) name = "SIGSEGV";
        else if (sig == SIGABRT) name = "SIGABRT";
        else if (sig == SIGBUS) name = "SIGBUS";
        else if (sig == SIGFPE) name = "SIGFPE";
        char buf[160];
        int len = std::snprintf(
            buf,
            sizeof(buf),
            "23:59:59.999 E [Crash] FATAL NATIVE SIGNAL %d (%s) addr=%p\n",
            sig,
            name,
            info ? info->si_addr : nullptr);
        if (len > 0) {
            (void)write(g_logFd, buf, static_cast<size_t>(len));
            fsync(g_logFd);
        }
    }
    struct sigaction* oldAct = nullptr;
    if (sig == SIGSEGV) oldAct = &g_oldSigSegv;
    else if (sig == SIGABRT) oldAct = &g_oldSigAbrt;
    else if (sig == SIGBUS) oldAct = &g_oldSigBus;
    else if (sig == SIGFPE) oldAct = &g_oldSigFpe;
    if (oldAct && oldAct->sa_handler != SIG_DFL && oldAct->sa_handler != SIG_IGN) {
        sigaction(sig, oldAct, nullptr);
    } else {
        signal(sig, SIG_DFL);
    }
    raise(sig);
}

void installCrashHandler() {
    if (g_crashHandlerInstalled) return;
    g_crashHandlerInstalled = true;
    struct sigaction sa{};
    sa.sa_sigaction = crashSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, &g_oldSigSegv);
    sigaction(SIGABRT, &sa, &g_oldSigAbrt);
    sigaction(SIGBUS, &sa, &g_oldSigBus);
    sigaction(SIGFPE, &sa, &g_oldSigFpe);
}

void initLogFileLocked(const std::string& path) {
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
        g_logFd = -1;
    }
    g_logFilePath = path;
    if (path.empty()) return;

    // 读取历史持久化日志（包括上次闪退前最后写入的记录）
    FILE* rf = std::fopen(path.c_str(), "rb");
    if (rf) {
        std::fseek(rf, 0, SEEK_END);
        long sz = std::ftell(rf);
        if (sz > static_cast<long>(kMaxLogFileBytes)) {
            std::fseek(rf, sz - static_cast<long>(kMaxLogFileBytes / 2), SEEK_SET);
            // 跳过半行
            int ch;
            while ((ch = std::fgetc(rf)) != EOF && ch != '\n') {}
        } else {
            std::fseek(rf, 0, SEEK_SET);
        }
        std::deque<std::string> restored;
        char lineBuf[2048];
        while (std::fgets(lineBuf, sizeof(lineBuf), rf)) {
            size_t len = std::strlen(lineBuf);
            while (len > 0 && (lineBuf[len - 1] == '\n' || lineBuf[len - 1] == '\r')) {
                lineBuf[--len] = '\0';
            }
            if (len > 0) {
                restored.emplace_back(lineBuf);
                if (restored.size() > kMaxLogLines) {
                    restored.pop_front();
                }
            }
        }
        std::fclose(rf);
        if (sz > static_cast<long>(kMaxLogFileBytes)) {
            FILE* wf = std::fopen(path.c_str(), "wb");
            if (wf) {
                for (const auto& l : restored) {
                    std::fwrite(l.data(), 1, l.size(), wf);
                    std::fputc('\n', wf);
                }
                std::fclose(wf);
            }
        }
        for (auto& l : restored) {
            g_logLines.push_back(std::move(l));
            if (g_logLines.size() > kMaxLogLines) {
                g_logLines.pop_front();
            }
        }
    }

    g_logFile = std::fopen(path.c_str(), "ab");
    if (g_logFile) {
        g_logFd = fileno(g_logFile);
    }
    installCrashHandler();
}

std::atomic<bool> g_logEnabled{true};

// 同时写入 logcat、内存环形缓冲区与持久化日志文件，闪退后重启仍可查看。
void logMessage(int priority, const char* fmt, ...) {
    if (!g_logEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    char body[4096];
    vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);

    __android_log_write(priority, LOG_TAG, body);

    char level = 'I';
    switch (priority) {
        case ANDROID_LOG_DEBUG:
            level = 'D';
            break;
        case ANDROID_LOG_WARN:
            level = 'W';
            break;
        case ANDROID_LOG_ERROR:
            level = 'E';
            break;
        default:
            break;
    }

    const auto now = std::chrono::system_clock::now();
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()) %
                        1000;
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_r(&seconds, &local);
    char stamp[16];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &local);

    char line[4200];
    std::snprintf(
        line,
        sizeof(line),
        "%s.%03d %c %s",
        stamp,
        static_cast<int>(millis.count()),
        level,
        body);

    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logLines.emplace_back(line);
    if (g_logLines.size() > kMaxLogLines) {
        g_logLines.pop_front();
    }
    if (g_logFile) {
        std::fwrite(line, 1, std::strlen(line), g_logFile);
        std::fputc('\n', g_logFile);
        std::fflush(g_logFile);
    }
}

} // namespace

#define LOGD(...) logMessage(ANDROID_LOG_DEBUG, __VA_ARGS__)
#define LOGI(...) logMessage(ANDROID_LOG_INFO, __VA_ARGS__)
#define LOGW(...) logMessage(ANDROID_LOG_WARN, __VA_ARGS__)
#define LOGE(...) logMessage(ANDROID_LOG_ERROR, __VA_ARGS__)
