// The Jobs window runs in a process of its own (tape-decode-gui --jobs), so
// that it, and the exports it runs, outlive the main windows. There is one per
// user: starting it again brings the existing window to the front.
#pragma once

#include <QLocalServer>
#include <QLockFile>
#include <QString>

#include <functional>
#include <memory>

class JobsInstance
{
public:
    // Starts the Jobs process; an existing one comes to the front instead.
    static bool launch(QString *error);

    // In the Jobs process: true if it is the only one. Otherwise the existing
    // one was told to show its window, or *error says why that failed.
    bool acquire(QString *error);
    // Called whenever another start asks for the window.
    void onShowRequested(const std::function<void()> &fn);

private:
    std::unique_ptr<QLockFile> m_lock;
    QLocalServer m_server;
};
