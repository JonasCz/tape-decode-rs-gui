#include "export/exportpriority.h"

#include <QThread>

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/resource.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/syscall.h>
#include <unistd.h>
#endif

ExportPriority exportPriorityFromName(const QString &name)
{
    if (name == QLatin1String("low"))
        return ExportPriority::Low;
    if (name == QLatin1String("idle"))
        return ExportPriority::Idle;
    return ExportPriority::Normal;
}

#ifdef Q_OS_WIN

namespace {

// Static initialisers run on the main (GUI) thread.
const DWORD g_mainThread = GetCurrentThreadId();

DWORD priorityClass(ExportPriority p)
{
    return p == ExportPriority::Idle ? IDLE_PRIORITY_CLASS : BELOW_NORMAL_PRIORITY_CLASS;
}

// Whether `wanted` is below the class the process has.
bool lowers(DWORD current, DWORD wanted)
{
    return current != 0 && current != wanted && current != IDLE_PRIORITY_CLASS;
}

} // namespace

void runAtPriority(ExportPriority priority, const std::function<void()> &fn)
{
    const DWORD before = GetPriorityClass(GetCurrentProcess());
    if (priority == ExportPriority::Normal || !lowers(before, priorityClass(priority))) {
        fn();
        return;
    }
    // Not when the export itself runs on the main thread (no window then).
    HANDLE gui = GetCurrentThreadId() != g_mainThread
        ? OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, g_mainThread)
        : nullptr;
    const int guiBefore = gui ? GetThreadPriority(gui) : THREAD_PRIORITY_NORMAL;
    if (gui)
        SetThreadPriority(gui, THREAD_PRIORITY_HIGHEST);
    SetPriorityClass(GetCurrentProcess(), priorityClass(priority));
    fn();
    SetPriorityClass(GetCurrentProcess(), before);
    if (gui) {
        if (guiBefore != THREAD_PRIORITY_ERROR_RETURN)
            SetThreadPriority(gui, guiBefore);
        CloseHandle(gui);
    }
}

void lowerProcessPriority(qint64 pid, ExportPriority priority)
{
    if (priority == ExportPriority::Normal || pid <= 0)
        return;
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h)
        return;
    if (lowers(GetPriorityClass(h), priorityClass(priority)))
        SetPriorityClass(h, priorityClass(priority));
    CloseHandle(h);
}

#else

namespace {
int niceValue(ExportPriority p)
{
    return p == ExportPriority::Idle ? 19 : 10;
}
} // namespace

void runAtPriority(ExportPriority priority, const std::function<void()> &fn)
{
    if (priority == ExportPriority::Normal) {
        fn();
        return;
    }
#if defined(Q_OS_LINUX)
    // A thread of its own: without privileges a nice value cannot be lowered again.
    std::unique_ptr<QThread> thread(QThread::create([&] {
        const id_t tid = id_t(::syscall(SYS_gettid));
        if (::getpriority(PRIO_PROCESS, tid) < niceValue(priority))
            ::setpriority(PRIO_PROCESS, tid, niceValue(priority));
        fn();
    }));
    thread->start();
    thread->wait();
#elif defined(Q_OS_MACOS)
    const bool background = priority == ExportPriority::Idle && ::setpriority(PRIO_DARWIN_PROCESS, 0, PRIO_DARWIN_BG) == 0;
    fn();
    if (background)
        ::setpriority(PRIO_DARWIN_PROCESS, 0, 0);
#else
    fn();
#endif
}

void lowerProcessPriority(qint64 pid, ExportPriority priority)
{
    if (priority == ExportPriority::Normal || pid <= 0)
        return;
    if (::getpriority(PRIO_PROCESS, id_t(pid)) < niceValue(priority))
        ::setpriority(PRIO_PROCESS, id_t(pid), niceValue(priority));
}

#endif
