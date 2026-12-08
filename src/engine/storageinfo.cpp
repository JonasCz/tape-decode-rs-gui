#include "engine/storageinfo.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#ifdef Q_OS_WIN
#include <windows.h>
#include <winioctl.h>
#elif defined(Q_OS_LINUX)
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

QString storageKindName(StorageKind kind)
{
    switch (kind) {
    case StorageKind::Rotational:
        return QStringLiteral("HDD");
    case StorageKind::SolidState:
        return QStringLiteral("SSD");
    case StorageKind::Unknown:
        break;
    }
    return QStringLiteral("unknown");
}

#ifdef Q_OS_WIN

StorageKind storageKind(const QString &path)
{
    const std::wstring file = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
    wchar_t mount[MAX_PATH];
    if (!GetVolumePathNameW(file.c_str(), mount, MAX_PATH))
        return StorageKind::Unknown;
    // "\\?\Volume{GUID}\" for local volumes (fails for network shares).
    wchar_t volume[MAX_PATH];
    if (!GetVolumeNameForVolumeMountPointW(mount, volume, MAX_PATH))
        return StorageKind::Unknown;
    std::wstring device(volume);
    if (!device.empty() && device.back() == L'\\')
        device.pop_back(); // the volume device itself, not its root directory
    // No access rights needed for the storage property query.
    HANDLE h = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return StorageKind::Unknown;
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    query.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR desc{};
    DWORD bytes = 0;
    const BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &desc, sizeof(desc), &bytes, nullptr);
    CloseHandle(h);
    if (!ok || bytes < sizeof(desc))
        return StorageKind::Unknown; // e.g. a volume spanning disks
    return desc.IncursSeekPenalty ? StorageKind::Rotational : StorageKind::SolidState;
}

#elif defined(Q_OS_LINUX)

StorageKind storageKind(const QString &path)
{
    struct stat st;
    if (stat(QFile::encodeName(path).constData(), &st) != 0)
        return StorageKind::Unknown;
    // /sys/dev/block/M:m is the disk or a partition of it (whose disk is the
    // parent directory); device-mapper/md devices have their own queue.
    const QString dev = QStringLiteral("/sys/dev/block/%1:%2").arg(major(st.st_dev)).arg(minor(st.st_dev));
    const QString real = QFileInfo(dev).canonicalFilePath();
    if (real.isEmpty())
        return StorageKind::Unknown;
    for (const QString &dir : {real, QFileInfo(real).path()}) {
        QFile f(dir + QStringLiteral("/queue/rotational"));
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray v = f.readAll().trimmed();
            if (v == "1")
                return StorageKind::Rotational;
            if (v == "0")
                return StorageKind::SolidState;
        }
    }
    return StorageKind::Unknown;
}

#else

StorageKind storageKind(const QString &)
{
    return StorageKind::Unknown;
}

#endif
