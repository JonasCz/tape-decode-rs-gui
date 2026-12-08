// Conversions between our in-memory field types (engine/fielddata.h) and the
// tbc-tools metadata model (TbcMetaData::VideoParameters / Field), without
// files. The results equal what TbcMetaData::read() builds from a .tbc.json
// carrying the same values; the golden tests in tests/stages check that.
#pragma once

#include "engine/fielddata.h"

#include "tbcmetadata.h"

#include <QPair>
#include <QString>
#include <QVector>

namespace TbcAdapter {

// VideoParams -> TbcMetaData::VideoParameters, as TbcMetaData::read() would:
//  - system parsed with parseVideoSystemName() ("PAL", "NTSC", "PAL-M", "SECAM", ...)
//  - IRE levels rounded with llround (JsonReader reads them into qint32)
//  - fSC and the default active line ranges of the system
//    (initialiseVideoSystemParameters + LineParameters::applyTo)
//  - SECAM/MESECAM: chromaDecoder defaults to "secam"
// Returns false (and sets *error) for an unknown system or invalid geometry.
bool toVideoParameters(const VideoParams &in, TbcMetaData::VideoParameters &out, QString *error = nullptr);

// System name to use for decoder selection: in.system, except "SECAM" when the
// colour system is SECAM but the decoder reported "PAL" (workaround).
QString effectiveSystemName(const VideoParams &in);

// Colour subcarrier frequency TbcMetaData assigns to a system (mirrors the
// VIDEO_SYSTEM_DEFAULTS table in upstream tbcmetadata.cpp).
double subcarrierFrequency(VideoSystem system);

// FieldData -> TbcMetaData::Field (seqNo, isFirstField, syncConf, fieldPhaseID,
// fileLoc, decodeFaults, vitsMetrics, dropOuts; pad / secamFirstLineIsRed /
// medianBurstIRE / diskLoc from infoJson when present).
TbcMetaData::Field toField(const FieldData &in);

// Frame pairing as TbcMetaData::getFirstFieldNumber/getSecondFieldNumber do it
// for a field sequence whose element 0 is field 1 of the capture.
// Returns (firstFieldIndex, secondFieldIndex) per frame, in frame order; the
// number of frames is TbcMetaData::getNumberOfFrames(). Null entries count as
// second fields. reverse = tbc-chroma-decoder / tbc-dropout-correct -r.
QVector<QPair<int, int>> pairFields(const QVector<FieldPtr> &fields, bool reverse = false);

// True for tape captures (tbc-video-export TBCJsonHelper.is_tape_source).
bool isTapeSource(const VideoParams &vp);

} // namespace TbcAdapter
