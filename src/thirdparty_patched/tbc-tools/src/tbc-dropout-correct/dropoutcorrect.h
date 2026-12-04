// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.h
// Upstream commit: e57936d6615164864c6bd1560e86dce081b28b6b
// Local changes (each marked `// LOCAL:`):
//   - DropOutCorrect is no longer a QThread fed by CorrectorPool/SourceVideo: the QThread base, Q_OBJECT, run(), the abort flag and the CorrectorPool reference are removed.
//   - new constructor taking the source's VideoParameters, and new public correctFrame(): the per-frame body of upstream run() for a single source (no multi-source VBI mapping), on in-memory field data.
//   - Statistics is public so callers can read the per-frame counters.
//   - the correction algorithm (correctField, populateDropoutsVector, setDropOutLocations, findReplacementLine, findPotentialReplacementLine, correctDropOut) is unchanged.
// See docs/UPSTREAM.md (D3).
// END-PROVENANCE
/************************************************************************

    dropoutcorrect.h

    tbc-dropout-correct - Dropout correction for ld-decode
    Copyright (C) 2018-2020 Simon Inns
    Copyright (C) 2019-2020 Adam Sampson

    This file is part of tbc-tools.

    tbc-dropout-correct is free software: you can redistribute it and/or
    modify it under the terms of the GNU General Public License as
    published by the Free Software Foundation, either version 3 of the
    License, or (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.

************************************************************************/

#ifndef DROPOUTCORRECT_H
#define DROPOUTCORRECT_H

// LOCAL: QObject/QThread/QAtomicInt/QElapsedTimer includes dropped (no thread)
#include <QDebug>

#include "sourcevideo.h"
#include "tbcmetadata.h"

// LOCAL: no CorrectorPool forward declaration

class DropOutCorrect // LOCAL: was `: public QThread` with Q_OBJECT
{
public:
    // LOCAL: was DropOutCorrect(QAtomicInt&, CorrectorPool&, QObject*); run() removed
    explicit DropOutCorrect(const TbcMetaData::VideoParameters &videoParameters);

    // LOCAL: moved from private so callers can read the per-frame counters
    // Statistics
    struct Statistics {
        qint32 sameSourceConcealment;
        qint32 multiSourceConcealment;
        qint32 multiSourceCorrection;
        qint32 totalReplacementDistance;
    };

    // LOCAL: the per-frame body of upstream run() for a single source.
    // Corrects the first field (using the original second field as the other
    // field), then the second field (using the corrected first field), in place.
    void correctFrame(SourceVideo::Data &firstFieldData, const TbcMetaData::Field &firstFieldMetadata,
                      SourceVideo::Data &secondFieldData, const TbcMetaData::Field &secondFieldMetadata,
                      bool intraField, bool overCorrect, Statistics &statistics);

private:
    enum Location {
        visibleLine,
        colourBurst,
        unknown
    };

    struct DropOutLocation {
        qint32 fieldLine;
        qint32 startx;
        qint32 endx;
        Location location;
    };

    struct Replacement {
        // The default value is no replacement
        Replacement() : isSameField(true), fieldLine(-1) {}

        bool isSameField;
        qint32 fieldLine;

        qint32 sourceNumber;
        double quality;

        qint32 distance;
    };

    // LOCAL: Statistics moved to the public section; abort flag and CorrectorPool removed

    QVector<TbcMetaData::VideoParameters> videoParameters;

    void correctField(const QVector<QVector<DropOutLocation> > &thisFieldDropouts,
                      const QVector<QVector<DropOutLocation> > &otherFieldDropouts,
                      QVector<SourceVideo::Data> &thisFieldData, const QVector<SourceVideo::Data> &otherFieldData,
                      bool thisFieldIsFirst, bool intraField, const QVector<qint32> &availableSourcesForFrame,
                      const QVector<double> &sourceFrameQuality, Statistics &statistics);
    QVector<DropOutLocation> populateDropoutsVector(TbcMetaData::Field field, bool overCorrect);
    QVector<DropOutLocation> setDropOutLocations(QVector<DropOutLocation> dropOuts);
    Replacement findReplacementLine(const QVector<QVector<DropOutLocation>> &thisFieldDropouts,
                                    const QVector<QVector<DropOutLocation>> &otherFieldDropouts,
                                    qint32 dropOutIndex, bool thisFieldIsFirst, bool matchChromaPhase,
                                    bool isColourBurst, bool intraField, const QVector<qint32> &availableSourcesForFrame,
                                    const QVector<double> &sourceFrameQuality);
    void findPotentialReplacementLine(const QVector<QVector<DropOutLocation>> &targetDropouts, qint32 targetIndex,
                                      const QVector<QVector<DropOutLocation>> &sourceDropouts, bool isSameField,
                                      qint32 sourceOffset, qint32 stepAmount,
                                      qint32 sourceNo, const QVector<double> &sourceFrameQuality,
                                      QVector<Replacement> &candidates);
    void correctDropOut(const DropOutLocation &dropOut,
                        const Replacement &replacement, const Replacement &chromaReplacement,
                        QVector<SourceVideo::Data> &thisFieldData, const QVector<SourceVideo::Data> &otherFieldData,
                        Statistics &statistics);
};

#endif // DROPOUTCORRECT_H
