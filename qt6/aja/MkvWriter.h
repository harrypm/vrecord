// SPDX-License-Identifier: MIT
// A small live Matroska writer for vrecord-aja: one video track (v210 in a
// BITMAPINFOHEADER, or UYVY as V_UNCOMPRESSED) and one 32-bit PCM track,
// one Cluster per frame. The Segment has an unknown size, so the stream can
// go straight into a pipe; ffmpeg's matroska demuxer reads it as it comes.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace mkv {

enum : uint32_t {
    kEBML = 0x1A45DFA3, kEBMLVersion = 0x4286, kEBMLReadVersion = 0x42F7, kEBMLMaxIDLength = 0x42F2,
    kEBMLMaxSizeLength = 0x42F3, kDocType = 0x4282, kDocTypeVersion = 0x4287, kDocTypeReadVersion = 0x4285,
    kSegment = 0x18538067, kInfo = 0x1549A966, kTimestampScale = 0x2AD7B1, kMuxingApp = 0x4D80,
    kWritingApp = 0x5741, kTracks = 0x1654AE6B, kTrackEntry = 0xAE, kTrackNumber = 0xD7, kTrackUID = 0x73C5,
    kTrackType = 0x83, kFlagLacing = 0x9C, kCodecID = 0x86, kCodecPrivate = 0x63A2,
    kDefaultDuration = 0x23E383, kLanguage = 0x22B59C, kVideo = 0xE0, kPixelWidth = 0xB0,
    kPixelHeight = 0xBA, kFlagInterlaced = 0x9A, kFieldOrder = 0x9D, kColourSpace = 0x2EB524,
    kColour = 0x55B0, kMatrixCoefficients = 0x55B1, kRange = 0x55B9, kTransferCharacteristics = 0x55BA,
    kPrimaries = 0x55BB, kAudio = 0xE1, kSamplingFrequency = 0xB5, kChannels = 0x9F, kBitDepth = 0x6264,
    kTags = 0x1254C367, kTag = 0x7373, kTargets = 0x63C0, kTagTrackUID = 0x63C5, kSimpleTag = 0x67C8,
    kTagName = 0x45A3, kTagString = 0x4487, kCluster = 0x1F43B675, kTimestamp = 0xE7, kSimpleBlock = 0xA3,
};

// EBML element bytes, built in memory (headers and small elements only)
class Buffer {
public:
    std::vector<uint8_t> bytes;

    void put8(uint8_t value) { bytes.push_back(value); }
    void putBytes(const void* data, size_t size) {
        const auto* p = static_cast<const uint8_t*>(data);
        bytes.insert(bytes.end(), p, p + size);
    }
    // element IDs keep their length marker bits
    void id(uint32_t value) {
        if (value > 0xFFFFFF) put8(uint8_t(value >> 24));
        if (value > 0xFFFF) put8(uint8_t(value >> 16));
        if (value > 0xFF) put8(uint8_t(value >> 8));
        put8(uint8_t(value));
    }
    // the shortest size field; an all-ones field would mean "unknown size"
    void size(uint64_t value) {
        int length = 1;
        while (length < 8 && value >= (uint64_t(1) << (7 * length)) - 1) {
            ++length;
        }
        const uint64_t marked = value | (uint64_t(1) << (7 * length));
        for (int i = length - 1; i >= 0; --i) {
            put8(uint8_t(marked >> (8 * i)));
        }
    }
    void unknownSize() {
        put8(0x01);
        for (int i = 0; i < 7; ++i) put8(0xFF);
    }
    void uinteger(uint32_t element, uint64_t value) {
        int length = 1;
        while (length < 8 && (value >> (8 * length)) != 0) {
            ++length;
        }
        id(element);
        size(uint64_t(length));
        for (int i = length - 1; i >= 0; --i) {
            put8(uint8_t(value >> (8 * i)));
        }
    }
    void real(uint32_t element, double value) {
        uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        id(element);
        size(8);
        for (int i = 7; i >= 0; --i) {
            put8(uint8_t(bits >> (8 * i)));
        }
    }
    void string(uint32_t element, const std::string& value) {
        id(element);
        size(value.size());
        putBytes(value.data(), value.size());
    }
    void binary(uint32_t element, const void* data, size_t length) {
        id(element);
        size(length);
        putBytes(data, length);
    }
    void master(uint32_t element, const Buffer& children) {
        id(element);
        size(children.bytes.size());
        putBytes(children.bytes.data(), children.bytes.size());
    }
};

struct VideoTrack {
    int width = 0;
    int height = 0;
    bool v210 = true;             // false: 8-bit UYVY
    uint64_t frameBytes = 0;
    uint64_t defaultDurationNs = 0;
    int fieldOrder = 0;           // Matroska: 0 progressive, 1 top first, 6 bottom first
    int matrix = 1;               // ISO/IEC 23091-4 codes: 1 BT.709, 5 BT.470BG, 6 SMPTE 170M
    int primaries = 1;
    int transfer = 1;
};

struct AudioTrack {
    int channels = 0;             // 0: no audio track
    int bits = 32;
    double rate = 48000.0;
};

inline void putLE32(Buffer& b, uint32_t value) {
    for (int i = 0; i < 4; ++i) b.put8(uint8_t(value >> (8 * i)));
}
inline void putLE16(Buffer& b, uint16_t value) {
    b.put8(uint8_t(value));
    b.put8(uint8_t(value >> 8));
}

// EBML header, Segment (unknown size), Info, Tracks and the timecode tag:
// everything before the first Cluster
inline std::vector<uint8_t> streamHeader(const VideoTrack& video, const AudioTrack& audio, const std::string& timecode,
                                         const std::string& writingApp) {
    Buffer ebml;
    ebml.uinteger(kEBMLVersion, 1);
    ebml.uinteger(kEBMLReadVersion, 1);
    ebml.uinteger(kEBMLMaxIDLength, 4);
    ebml.uinteger(kEBMLMaxSizeLength, 8);
    ebml.string(kDocType, "matroska");
    ebml.uinteger(kDocTypeVersion, 4);
    ebml.uinteger(kDocTypeReadVersion, 2);
    Buffer out;
    out.master(kEBML, ebml);

    out.id(kSegment);
    out.unknownSize();

    Buffer info;
    info.uinteger(kTimestampScale, 1000);   // timestamps in microseconds
    info.string(kMuxingApp, writingApp);
    info.string(kWritingApp, writingApp);
    out.master(kInfo, info);

    Buffer tracks;
    {
        Buffer entry;
        entry.uinteger(kTrackNumber, 1);
        entry.uinteger(kTrackUID, 1);
        entry.uinteger(kTrackType, 1);
        entry.uinteger(kFlagLacing, 0);
        entry.string(kLanguage, "und");
        if (video.v210) {
            // v210 has no Matroska codec ID of its own: VfW mapping, as
            // ffmpeg's muxer writes it
            entry.string(kCodecID, "V_MS/VFW/FOURCC");
            Buffer bih;
            putLE32(bih, 40);
            putLE32(bih, uint32_t(video.width));
            putLE32(bih, uint32_t(video.height));
            putLE16(bih, 1);
            putLE16(bih, 20);
            bih.putBytes("v210", 4);
            putLE32(bih, uint32_t(video.frameBytes));
            putLE32(bih, 0);
            putLE32(bih, 0);
            putLE32(bih, 0);
            putLE32(bih, 0);
            entry.binary(kCodecPrivate, bih.bytes.data(), bih.bytes.size());
        } else {
            entry.string(kCodecID, "V_UNCOMPRESSED");
        }
        entry.uinteger(kDefaultDuration, video.defaultDurationNs);
        Buffer v;
        v.uinteger(kPixelWidth, uint64_t(video.width));
        v.uinteger(kPixelHeight, uint64_t(video.height));
        v.uinteger(kFlagInterlaced, video.fieldOrder == 0 ? 2 : 1);
        v.uinteger(kFieldOrder, uint64_t(video.fieldOrder));
        if (!video.v210) {
            v.binary(kColourSpace, "UYVY", 4);
        }
        Buffer colour;
        colour.uinteger(kMatrixCoefficients, uint64_t(video.matrix));
        colour.uinteger(kRange, 1);   // broadcast range
        colour.uinteger(kTransferCharacteristics, uint64_t(video.transfer));
        colour.uinteger(kPrimaries, uint64_t(video.primaries));
        v.master(kColour, colour);
        entry.master(kVideo, v);
        tracks.master(kTrackEntry, entry);
    }
    if (audio.channels > 0) {
        Buffer entry;
        entry.uinteger(kTrackNumber, 2);
        entry.uinteger(kTrackUID, 2);
        entry.uinteger(kTrackType, 2);
        entry.uinteger(kFlagLacing, 0);
        entry.string(kLanguage, "und");
        entry.string(kCodecID, "A_PCM/INT/LIT");
        Buffer a;
        a.real(kSamplingFrequency, audio.rate);
        a.uinteger(kChannels, uint64_t(audio.channels));
        a.uinteger(kBitDepth, uint64_t(audio.bits));
        entry.master(kAudio, a);
        tracks.master(kTrackEntry, entry);
    }
    out.master(kTracks, tracks);

    if (!timecode.empty()) {
        // the start timecode on the video track: ffmpeg reads it into the
        // stream's "timecode" metadata, as the DeckLink demuxer sets it
        Buffer targets;
        targets.uinteger(kTagTrackUID, 1);
        Buffer simple;
        simple.string(kTagName, "TIMECODE");
        simple.string(kTagString, timecode);
        Buffer tag;
        tag.master(kTargets, targets);
        tag.master(kSimpleTag, simple);
        Buffer tags;
        tags.master(kTag, tag);
        out.master(kTags, tags);
    }
    return out.bytes;
}

// one Cluster: the frame's video block and its audio block, both at the
// cluster's timestamp. Returns false when the output is gone.
inline bool writeCluster(FILE* out, int64_t timestampUs, const uint8_t* video, size_t videoBytes, const uint8_t* audio,
                         size_t audioBytes) {
    Buffer stamp;
    stamp.uinteger(kTimestamp, uint64_t(timestampUs));
    const auto blockHeader = [](uint8_t track, size_t payload) {
        Buffer b;
        b.id(kSimpleBlock);
        b.size(uint64_t(payload) + 4);
        b.put8(uint8_t(0x80 | track));   // track number as a one-byte vint
        b.put8(0);                       // timestamp relative to the cluster (int16)
        b.put8(0);
        b.put8(0x80);                    // keyframe
        return b;
    };
    const Buffer videoHeader = blockHeader(1, videoBytes);
    Buffer audioHeader;
    if (audio && audioBytes > 0) {
        audioHeader = blockHeader(2, audioBytes);
    }
    const uint64_t clusterSize = stamp.bytes.size() + videoHeader.bytes.size() + videoBytes + audioHeader.bytes.size()
                                 + (audioHeader.bytes.empty() ? 0 : audioBytes);
    Buffer head;
    head.id(kCluster);
    head.size(clusterSize);
    head.putBytes(stamp.bytes.data(), stamp.bytes.size());
    head.putBytes(videoHeader.bytes.data(), videoHeader.bytes.size());
    if (std::fwrite(head.bytes.data(), 1, head.bytes.size(), out) != head.bytes.size()) return false;
    if (videoBytes && std::fwrite(video, 1, videoBytes, out) != videoBytes) return false;
    if (!audioHeader.bytes.empty()) {
        if (std::fwrite(audioHeader.bytes.data(), 1, audioHeader.bytes.size(), out) != audioHeader.bytes.size()) return false;
        if (std::fwrite(audio, 1, audioBytes, out) != audioBytes) return false;
    }
    return std::fflush(out) == 0;
}

}   // namespace mkv
