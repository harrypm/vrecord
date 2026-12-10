/*
 * File:        tbcmetadata.h (VrecordQt6 scopes)
 * Purpose:     The parts of tbc-tools' TbcMetaData that the scope code copied
 *              from tbc-tools / tbc-analyse uses: the global VideoSystem enum
 *              and VideoParameters' level and geometry fields.
 *
 * The enum is tbc-tools' src/library/tbc/tbcmetadata.h verbatim (same values,
 * same order), so cvbs_signal_constants.h and amplitude_conversion.h compile
 * unchanged. VideoParameters keeps only the members the scopes read; vrecord
 * fills them from the decoded 4:2:2 picture it receives (scopes/ScopeTypes.h),
 * not from a .tbc.json.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2018-2025 Simon Inns (tbc-tools tbcmetadata.h)
 */

#ifndef VRECORD_SCOPES_TBCMETADATA_H
#define VRECORD_SCOPES_TBCMETADATA_H

#include <QtGlobal>

enum VideoSystem {
    PAL = 0,    // 625-line PAL
    NTSC,       // 525-line NTSC
    PAL_M,      // 525-line PAL
    SECAM,      // 625-line SECAM (FM chroma)
    MESECAM,    // 625-line MESECAM (FM chroma, VHS-style) — same decode as SECAM
};

class TbcMetaData
{
public:
    struct VideoParameters {
        VideoSystem system = NTSC;

        qint32 activeVideoStart = -1;
        qint32 activeVideoEnd = -1;

        qint32 white16bIre = -1;
        qint32 black16bIre = -1;
        qint32 blanking16bIre = -1;

        qint32 fieldWidth = -1;
        qint32 fieldHeight = -1;
        double sampleRate = -1.0;

        qint32 firstActiveFrameLine = -1;
        qint32 lastActiveFrameLine = -1;

        bool isValid = false;
    };
};

#endif // VRECORD_SCOPES_TBCMETADATA_H
