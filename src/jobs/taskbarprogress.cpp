#include "jobs/taskbarprogress.h"

#include <QGuiApplication>
#include <QWidget>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shobjidl.h>
#endif

TaskbarProgress TaskbarProgress::of(const QVector<QueueJob> &jobs)
{
    for (const QueueJob &j : jobs) {
        if (j.state != QLatin1String("running"))
            continue;
        TaskbarProgress p;
        p.fraction = std::clamp(j.progress, 0.0, 1.0);
        p.state = j.isPaused() ? Paused : p.fraction > 0 ? Normal : Indeterminate;
        return p;
    }
    return {};
}

void TaskbarProgress::apply(const QWidget *window) const
{
#ifdef Q_OS_WIN
    // Only the native platform plugin has real window handles (not "offscreen").
    if (!window->internalWinId() || QGuiApplication::platformName() != QLatin1String("windows"))
        return;
    // Qt has initialised COM on the GUI thread; the object lives as long as the process.
    static ITaskbarList3 *const taskbar = [] {
        ITaskbarList3 *t = nullptr;
        if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&t))))
            return static_cast<ITaskbarList3 *>(nullptr);
        if (FAILED(t->HrInit())) {
            t->Release();
            return static_cast<ITaskbarList3 *>(nullptr);
        }
        return t;
    }();
    if (!taskbar)
        return;
    const HWND hwnd = reinterpret_cast<HWND>(window->internalWinId());
    switch (state) {
    case None:
        taskbar->SetProgressState(hwnd, TBPF_NOPROGRESS);
        break;
    case Indeterminate:
        taskbar->SetProgressState(hwnd, TBPF_INDETERMINATE);
        break;
    case Normal:
    case Paused:
        taskbar->SetProgressState(hwnd, state == Paused ? TBPF_PAUSED : TBPF_NORMAL);
        taskbar->SetProgressValue(hwnd, ULONGLONG(fraction * 1000), 1000);
        break;
    }
#else
    Q_UNUSED(window);
#endif
}
