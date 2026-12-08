// What kind of drive a file lives on: the preview reads a capture on a
// spinning disk with one sequential reader (PreviewEngine, "Sequential input
// read-ahead").
#pragma once

#include <QString>

enum class StorageKind { Unknown, Rotational, SolidState };

// Windows: the seek penalty the volume's disk reports
// (IOCTL_STORAGE_QUERY_PROPERTY, StorageDeviceSeekPenaltyProperty). Linux:
// /sys/block/<disk>/queue/rotational of the file's block device. Elsewhere,
// and for network shares or volumes that do not answer: Unknown.
StorageKind storageKind(const QString &path);

QString storageKindName(StorageKind kind); // "HDD", "SSD", "unknown"
