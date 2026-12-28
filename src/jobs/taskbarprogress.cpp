#include "jobs/taskbarprogress.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QWidget>

#include <algorithm>

#include "jobs/jobspec.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <shobjidl.h>
#endif

TaskbarProgress TaskbarProgress::of(const QVector<QueueJob> &jobs)
{
    const auto running = std::find_if(jobs.cbegin(), jobs.cend(), [](const QueueJob &j) { return j.state == QLatin1String("running"); });
    if (running == jobs.cend())
        return {};

    // The finished jobs of this run: a runner starts the next job right after
    // the last one, so go back from the running job while there is no gap.
    constexpr int kMaxGapSeconds = 10;
    auto time = [](const QString &iso) { return QDateTime::fromString(iso, Qt::ISODateWithMs); };
    QVector<bool> finished(jobs.size(), false);
    QDateTime runStart = time(running->started);
    for (bool found = runStart.isValid(); found;) {
        found = false;
        for (int i = 0; i < jobs.size(); ++i) {
            if (finished[i] || !jobs[i].isFinished())
                continue;
            const QDateTime from = time(jobs[i].started), to = time(jobs[i].finished);
            if (!from.isValid() || !to.isValid() || to.secsTo(runStart) > kMaxGapSeconds)
                continue;
            finished[i] = found = true;
            runStart = std::min(runStart, from);
        }
    }

    // Jobs of unknown duration count as an average one.
    double known = 0;
    int knownCount = 0;
    QVector<double> seconds(jobs.size(), 0);
    auto counts = [&](int i) { return finished[i] || jobs[i].state == QLatin1String("running") || jobs[i].state == QLatin1String("waiting"); };
    for (int i = 0; i < jobs.size(); ++i) {
        if (!counts(i))
            continue;
        seconds[i] = jobSeconds(jobs[i].spec);
        known += seconds[i];
        knownCount += seconds[i] > 0;
    }
    const double average = knownCount ? known / knownCount : 1;
    double total = 0, done = 0;
    for (int i = 0; i < jobs.size(); ++i) {
        if (!counts(i))
            continue;
        const double weight = seconds[i] > 0 ? seconds[i] : average;
        total += weight;
        if (finished[i])
            done += weight;
        else if (jobs[i].state == QLatin1String("running"))
            done += weight * std::clamp(jobs[i].progress, 0.0, 1.0);
    }
    TaskbarProgress p;
    p.fraction = std::clamp(done / total, 0.0, 1.0);
    p.state = running->isPaused() ? Paused : p.fraction > 0 ? Normal : Indeterminate;
    return p;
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
