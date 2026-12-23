// SPDX-License-Identifier: MIT
// vrecord-aja: capture from an AJA card (libajantv2, AJA's NTV2 SDK) for
// Vrecord. The picture (10-bit v210 or 8-bit UYVY), the audio (48 kHz, 24-bit
// in a 32-bit word, as the card delivers it) and the start timecode go out
// as one live Matroska stream that ffmpeg reads from a pipe - the same way
// the GV-USB2 helper feeds it. --list and --detect report the cards, their
// inputs and the input signal for the Qt6 window and the shell backend.
//
// A simulated card ("sim") stands in for hardware in the tests: colour bars
// with a moving block and a 440 / 880 Hz tone, at the standard asked for or
// the one in VRECORD_AJA_SIM_STANDARD (or the file named by
// VRECORD_AJA_SIM_STANDARD_FILE, read again every second; "none" = no
// signal). --list shows it when VRECORD_AJA_SIMULATE=1.
//
// Messages go to stderr, one per line, starting "vrecord-aja: ". These are
// read by the Qt6 window:
//   vrecord-aja: input <code>|none|unsupported   what the input carries (at
//                start and whenever it changes)
//   vrecord-aja: capturing ...                   the stream has started
//   vrecord-aja: error: ...                      the capture could not run
//   vrecord-aja: end: N frames, R repeated (dropped by the card), B black
//                (no frames from the card)       the capture's totals
//
// A capture ends cleanly (the card's channel stopped and released) on
// SIGTERM / SIGINT, when the reader closes the pipe, and on Windows on the
// WM_CLOSE that QProcess::terminate() sends.

#include "MkvWriter.h"

#include "ajabase/system/process.h"
#include "ntv2card.h"
#include "ntv2devicescanner.h"
#include "ntv2formatdescriptor.h"
#include "ntv2utils.h"
#include "ntv2version.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace {

constexpr const char* kVersion = "1.0.0";
constexpr size_t kAudioBufferBytes = 401 * 1024;   // AJA's largest per-frame audio transfer
constexpr ULWord kAppSignature = NTV2_FOURCC('V', 'r', 'e', 'c');
constexpr double kPi = 3.14159265358979323846;

std::atomic<bool> g_quit{false};

void onSignal(int) {
    g_quit = true;
}

// asked to stop: a signal (SIGTERM, SIGINT), or on Windows the WM_CLOSE that
// QProcess::terminate() posts to the program's main thread - the only polite
// stop a console program can be sent there. The capture then ends cleanly
// (the card's channel stopped and released) instead of being killed
bool quitRequested() {
#ifdef _WIN32
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_CLOSE || message.message == WM_QUIT) {
            g_quit = true;
        }
    }
#endif
    return g_quit;
}

void note(const std::string& line) {
    std::fprintf(stderr, "vrecord-aja: %s\n", line.c_str());
    std::fflush(stderr);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// ------------------------------------------------------------------ modes

// vrecord's standards (the DeckLink four-character codes its STANDARD_OPTIONS
// carry): raster, frame rate and scan
struct Mode {
    const char* code;
    int width;
    int height;
    int rateNum;
    int rateDen;
    char scan;   // 'p' progressive, 't' top field first, 'b' bottom field first
};

const Mode kModes[] = {
    {"ntsc", 720, 486, 30000, 1001, 'b'}, {"pal", 720, 576, 25, 1, 't'},
    {"23ps", 1920, 1080, 24000, 1001, 'p'}, {"24ps", 1920, 1080, 24, 1, 'p'},
    {"Hp25", 1920, 1080, 25, 1, 'p'}, {"Hp29", 1920, 1080, 30000, 1001, 'p'},
    {"Hp30", 1920, 1080, 30, 1, 'p'}, {"Hi50", 1920, 1080, 25, 1, 't'},
    {"Hi59", 1920, 1080, 30000, 1001, 't'}, {"Hi60", 1920, 1080, 30, 1, 't'},
    {"Hp50", 1920, 1080, 50, 1, 'p'}, {"Hp59", 1920, 1080, 60000, 1001, 'p'},
    {"Hp60", 1920, 1080, 60, 1, 'p'}, {"hp50", 1280, 720, 50, 1, 'p'},
    {"hp59", 1280, 720, 60000, 1001, 'p'}, {"hp60", 1280, 720, 60, 1, 'p'},
    {"2d23", 2048, 1080, 24000, 1001, 'p'}, {"2d24", 2048, 1080, 24, 1, 'p'},
    {"2d25", 2048, 1080, 25, 1, 'p'}, {"2d29", 2048, 1080, 30000, 1001, 'p'},
    {"2d30", 2048, 1080, 30, 1, 'p'}, {"2d50", 2048, 1080, 50, 1, 'p'},
    {"2d59", 2048, 1080, 60000, 1001, 'p'}, {"2d60", 2048, 1080, 60, 1, 'p'},
};

// "ntsc", "pal " (vrecord's STANDARD), "NTSC", "Hi59 - 1080i59.94" (a
// STANDARD_CHOICE value) all name a mode; the HD codes are case-sensitive
const Mode* modeForCode(const std::string& text) {
    std::string code = trim(text);
    const size_t dash = code.find(" - ");
    if (dash != std::string::npos) {
        code = trim(code.substr(0, dash));
    }
    for (const Mode& mode : kModes) {
        if (code == mode.code) {
            return &mode;
        }
    }
    const std::string folded = lower(code);
    if (folded == "ntsc" || folded == "pal") {
        return modeForCode(folded);
    }
    return nullptr;
}

bool isUhdCode(const std::string& text) {
    const std::string code = trim(text).substr(0, 2);
    return code == "4k" || code == "4d";
}

uint64_t v210RowBytes(int width) {
    return uint64_t((width + 47) / 48) * 128;
}

uint64_t rowBytesFor(const Mode& mode, bool v210) {
    return v210 ? v210RowBytes(mode.width) : uint64_t(mode.width) * 2;
}

mkv::VideoTrack videoTrackFor(const Mode& mode, bool v210) {
    mkv::VideoTrack track;
    track.width = mode.width;
    track.height = mode.height;
    track.v210 = v210;
    track.frameBytes = rowBytesFor(mode, v210) * uint64_t(mode.height);
    track.defaultDurationNs = uint64_t(std::llround(1e9 * mode.rateDen / mode.rateNum));
    track.fieldOrder = mode.scan == 't' ? 1 : mode.scan == 'b' ? 6 : 0;
    // as vrecord's setparams marks them: SD 525 SMPTE 170M, 625 BT.470BG,
    // otherwise BT.709 (transfer BT.709 throughout)
    if (mode.height == 486 || mode.height == 480) {
        track.matrix = 6;
        track.primaries = 6;
    } else if (mode.height == 576) {
        track.matrix = 5;
        track.primaries = 5;
    }
    track.transfer = 1;
    return track;
}

int64_t frameTimestampUs(int64_t frame, const Mode& mode) {
    return int64_t(std::llround(double(frame) * 1e6 * mode.rateDen / mode.rateNum));
}

// samples of 48 kHz audio in frame n (NTSC: the 1602 / 1601 cadence)
int samplesInFrame(int64_t frame, const Mode& mode) {
    const int64_t num = int64_t(48000) * mode.rateDen;
    return int((frame + 1) * num / mode.rateNum - frame * num / mode.rateNum);
}

std::string timecodeString(int hours, int minutes, int seconds, int frames, bool drop) {
    char text[48];
    std::snprintf(text, sizeof text, "%02d:%02d:%02d%c%02d", hours, minutes, seconds, drop ? ';' : ':', frames);
    return text;
}

// --------------------------------------------------------------- options

struct Options {
    std::string action;
    std::string device = "0";
    std::string input = "SDI1";
    std::string standard = "auto";
    std::string pixelFormat = "v210";
    std::string audio = "auto";
    int channels = 8;
    std::string setup = "7.5";          // NTSC analog black: 7.5 IRE (US) or 0 (Japan)
    std::string component = "smpte";    // analog component levels: smpte or beta
    std::string timecode = "auto";
    std::string timecodeLog;
    std::string output = "-";
    long long frames = -1;
    double wait = -1;
    double statsInterval = 0;
};

void usage() {
    std::printf(
        "vrecord-aja %s - AJA capture for Vrecord (libajantv2 %d.%d.%d)\n"
        "\n"
        "  vrecord-aja --list                 cards, inputs and audio sources as JSON\n"
        "  vrecord-aja --detect [options]     the input's standard: a vrecord code, none or unsupported\n"
        "  vrecord-aja --capture [options]    a live Matroska stream to stdout (-o -)\n"
        "  vrecord-aja --version\n"
        "\n"
        "  --device D          card index, serial number or model name; sim = simulated card (0)\n"
        "  --input I           SDI1..SDI8, HDMI1..HDMI4, composite, svideo, component (SDI1)\n"
        "  --standard S        auto, or a vrecord code: ntsc, pal, Hi59, Hp25, hp59, 2d24 ... (auto)\n"
        "  --pixel-format P    v210 (10-bit) or uyvy (8-bit) (v210)\n"
        "  --audio A           auto (follows the input), embedded, hdmi, aes, analog, none (auto)\n"
        "  --channels N        2, 8 or 16 audio channels (8)\n"
        "  --setup S           NTSC analog black level: 7.5 (US) or 0 (Japan) (7.5)\n"
        "  --component C       analog component levels: smpte or beta (smpte)\n"
        "  --timecode T        auto, vitc, ltc, vitc2, none (auto)\n"
        "  --timecode-log F    write each frame's timecode to F\n"
        "  --frames N          stop after N frames\n"
        "  --wait S            seconds to wait for a signal when --standard is auto (until stopped)\n"
        "  --stats-interval S  frame / drop counts on stderr every S seconds (off)\n"
        "  -o F                output file, - for stdout (-)\n",
        kVersion, AJA_NTV2_SDK_VERSION_MAJOR, AJA_NTV2_SDK_VERSION_MINOR, AJA_NTV2_SDK_VERSION_POINT);
}

bool parseOptions(int argc, char** argv, Options* options, std::string* error) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&](std::string* out) {
            if (i + 1 >= argc) {
                *error = arg + " needs a value";
                return false;
            }
            *out = argv[++i];
            return true;
        };
        std::string text;
        if (arg == "--list" || arg == "--detect" || arg == "--capture" || arg == "--version" || arg == "--help" || arg == "-h") {
            options->action = arg == "-h" ? "help" : arg.substr(2);
        } else if (arg == "--device") {
            if (!value(&options->device)) return false;
        } else if (arg == "--input") {
            if (!value(&options->input)) return false;
        } else if (arg == "--standard") {
            if (!value(&options->standard)) return false;
        } else if (arg == "--pixel-format") {
            if (!value(&text)) return false;
            options->pixelFormat = lower(text);
            if (options->pixelFormat != "v210" && options->pixelFormat != "uyvy") {
                *error = "--pixel-format is v210 or uyvy";
                return false;
            }
        } else if (arg == "--audio") {
            if (!value(&text)) return false;
            options->audio = lower(text);
        } else if (arg == "--channels") {
            if (!value(&text)) return false;
            options->channels = std::atoi(text.c_str());
            if (options->channels != 2 && options->channels != 8 && options->channels != 16) {
                *error = "--channels is 2, 8 or 16";
                return false;
            }
        } else if (arg == "--setup") {
            if (!value(&options->setup)) return false;
        } else if (arg == "--component") {
            if (!value(&text)) return false;
            options->component = lower(text);
        } else if (arg == "--timecode") {
            if (!value(&text)) return false;
            options->timecode = lower(text);
        } else if (arg == "--timecode-log") {
            if (!value(&options->timecodeLog)) return false;
        } else if (arg == "--frames") {
            if (!value(&text)) return false;
            options->frames = std::atoll(text.c_str());
        } else if (arg == "--wait") {
            if (!value(&text)) return false;
            options->wait = std::atof(text.c_str());
        } else if (arg == "--stats-interval") {
            if (!value(&text)) return false;
            options->statsInterval = std::atof(text.c_str());
        } else if (arg == "-o" || arg == "--output") {
            if (!value(&options->output)) return false;
        } else {
            *error = "unknown option " + arg;
            return false;
        }
    }
    if (options->action.empty()) {
        options->action = "help";
    }
    return true;
}

bool isSimulated(const std::string& device) {
    const std::string folded = lower(trim(device));
    return folded == "sim" || folded == "simulated";
}

// ------------------------------------------------------------- the stream

// the Matroska stream, the per-frame timecode log, the counters
class StreamOut {
public:
    StreamOut(FILE* out, const Mode& mode, bool v210, int channels, FILE* timecodeLog)
        : m_out(out), m_mode(mode), m_v210(v210), m_channels(channels), m_timecodeLog(timecodeLog) {}

    // false: the reader is gone (ffmpeg stopped) or the output failed
    bool frame(int64_t frameIndex, const uint8_t* video, const uint8_t* audio, size_t audioBytes, const std::string& timecode) {
        if (!m_headerWritten) {
            mkv::AudioTrack audioTrack;
            audioTrack.channels = m_channels;
            const std::vector<uint8_t> header = mkv::streamHeader(videoTrackFor(m_mode, m_v210), audioTrack, timecode,
                                                                  std::string("vrecord-aja ") + kVersion);
            if (std::fwrite(header.data(), 1, header.size(), m_out) != header.size()) {
                return false;
            }
            m_headerWritten = true;
            if (!timecode.empty()) {
                note("timecode " + timecode);
            }
        }
        const int64_t pts = frameTimestampUs(frameIndex, m_mode);
        const uint64_t videoBytes = rowBytesFor(m_mode, m_v210) * uint64_t(m_mode.height);
        if (!mkv::writeCluster(m_out, pts, video, size_t(videoBytes), m_channels > 0 ? audio : nullptr, audioBytes)) {
            return false;
        }
        if (m_timecodeLog) {
            // as ffmpeg's metadata=mode=print writes it for a DeckLink capture
            std::fprintf(m_timecodeLog, "frame:%-4lld pts:%-7lld pts_time:%.6g\n", (long long)m_written, (long long)pts,
                         double(pts) / 1e6);
            if (!timecode.empty()) {
                std::fprintf(m_timecodeLog, "timecode=%s\n", timecode.c_str());
            }
        }
        ++m_written;
        return true;
    }

    long long written() const { return m_written; }

private:
    FILE* m_out;
    Mode m_mode;
    bool m_v210;
    int m_channels;
    FILE* m_timecodeLog;
    bool m_headerWritten = false;
    long long m_written = 0;
};

// ----------------------------------------------------------- picture work

// one row of 4:2:2 samples, 10-bit: Y per pixel, Cb / Cr per pixel pair
struct Row {
    std::vector<uint16_t> y;
    std::vector<uint16_t> cb;
    std::vector<uint16_t> cr;
};

void putLE32(uint8_t* out, uint32_t value) {
    out[0] = uint8_t(value);
    out[1] = uint8_t(value >> 8);
    out[2] = uint8_t(value >> 16);
    out[3] = uint8_t(value >> 24);
}

void packRow(const Row& row, int width, bool v210, uint8_t* out) {
    const int pairs = width / 2;
    const auto Y = [&](int x) { return uint32_t(row.y[size_t(std::min(x, width - 1))]); };
    const auto Cb = [&](int c) { return uint32_t(row.cb[size_t(std::min(c, pairs - 1))]); };
    const auto Cr = [&](int c) { return uint32_t(row.cr[size_t(std::min(c, pairs - 1))]); };
    if (!v210) {
        for (int c = 0; c < pairs; ++c) {
            out[4 * c + 0] = uint8_t((Cb(c) + 2) >> 2);
            out[4 * c + 1] = uint8_t((Y(2 * c) + 2) >> 2);
            out[4 * c + 2] = uint8_t((Cr(c) + 2) >> 2);
            out[4 * c + 3] = uint8_t((Y(2 * c + 1) + 2) >> 2);
        }
        return;
    }
    std::memset(out, 0, size_t(v210RowBytes(width)));
    for (int x = 0; x < width; x += 6) {
        const int c = x / 2;
        uint8_t* block = out + (x / 6) * 16;
        putLE32(block + 0, Cb(c) | Y(x) << 10 | Cr(c) << 20);
        putLE32(block + 4, Y(x + 1) | Cb(c + 1) << 10 | Y(x + 2) << 20);
        putLE32(block + 8, Cr(c + 1) | Y(x + 3) << 10 | Cb(c + 2) << 20);
        putLE32(block + 12, Y(x + 4) | Cr(c + 2) << 10 | Y(x + 5) << 20);
    }
}

// a black frame of the mode (Y 64, Cb / Cr 512)
std::vector<uint8_t> blackFrame(const Mode& mode, bool v210) {
    Row black;
    black.y.assign(size_t(mode.width), 64);
    black.cb.assign(size_t(mode.width / 2), 512);
    black.cr.assign(size_t(mode.width / 2), 512);
    const uint64_t rowBytes = rowBytesFor(mode, v210);
    std::vector<uint8_t> frame(size_t(rowBytes) * size_t(mode.height));
    packRow(black, mode.width, v210, frame.data());
    for (int line = 1; line < mode.height; ++line) {
        std::memcpy(frame.data() + size_t(line) * rowBytes, frame.data(), size_t(rowBytes));
    }
    return frame;
}

// the simulated card's picture: 75 % colour bars over a black band with a
// block moving across it (so a frozen picture shows)
class SimPicture {
public:
    SimPicture(const Mode& mode, bool v210) : m_mode(mode), m_v210(v210), m_rowBytes(rowBytesFor(mode, v210)) {
        const bool hd = mode.height > 576;
        const double kr = hd ? 0.2126 : 0.299;
        const double kb = hd ? 0.0722 : 0.114;
        const auto sample = [&](double r, double g, double b, uint16_t* y, uint16_t* cb, uint16_t* cr) {
            const double luma = kr * r + (1 - kr - kb) * g + kb * b;
            *y = uint16_t(std::lround(64 + 876 * luma));
            *cb = uint16_t(std::lround(512 + 896 * (b - luma) / (2 * (1 - kb))));
            *cr = uint16_t(std::lround(512 + 896 * (r - luma) / (2 * (1 - kr))));
        };
        static const double bars[7][3] = {{.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0},
                                          {.75, 0, .75}, {.75, 0, 0}, {0, 0, .75}};
        Row barRow;
        barRow.y.resize(size_t(mode.width));
        barRow.cb.resize(size_t(mode.width / 2));
        barRow.cr.resize(size_t(mode.width / 2));
        for (int x = 0; x < mode.width; x += 2) {
            const int bar = std::min(6, x * 7 / mode.width);
            uint16_t y, cb, cr;
            sample(bars[bar][0], bars[bar][1], bars[bar][2], &y, &cb, &cr);
            barRow.y[size_t(x)] = y;
            barRow.y[size_t(x + 1)] = y;
            barRow.cb[size_t(x / 2)] = cb;
            barRow.cr[size_t(x / 2)] = cr;
        }
        m_barRow.resize(size_t(m_rowBytes));
        packRow(barRow, mode.width, v210, m_barRow.data());
        m_bandTop = mode.height * 3 / 4;
        m_frame.resize(size_t(m_rowBytes) * size_t(mode.height));
        for (int line = 0; line < m_bandTop; ++line) {
            std::memcpy(m_frame.data() + size_t(line) * m_rowBytes, m_barRow.data(), size_t(m_rowBytes));
        }
        m_bandRow.y.resize(size_t(mode.width));
        m_bandRow.cb.assign(size_t(mode.width / 2), 512);
        m_bandRow.cr.assign(size_t(mode.width / 2), 512);
        m_packedBand.resize(size_t(m_rowBytes));
        m_black = blackFrame(mode, v210);
    }

    // the frame for frame n; black (no lock) when the input carries another standard
    const uint8_t* render(int64_t frame, bool locked) {
        if (!locked) {
            return m_black.data();
        }
        // the block crosses the picture in two seconds
        const int blockWidth = (m_mode.width / 8) & ~1;
        const double fps = double(m_mode.rateNum) / m_mode.rateDen;
        const int travel = m_mode.width - blockWidth;
        const int position = (int(std::llround(double(frame) * travel / (2 * fps))) % (2 * travel));
        const int left = (position < travel ? position : 2 * travel - position) & ~1;
        std::fill(m_bandRow.y.begin(), m_bandRow.y.end(), uint16_t(64));
        std::fill(m_bandRow.y.begin() + left, m_bandRow.y.begin() + left + blockWidth, uint16_t(940));
        packRow(m_bandRow, m_mode.width, m_v210, m_packedBand.data());
        for (int line = m_bandTop; line < m_mode.height; ++line) {
            std::memcpy(m_frame.data() + size_t(line) * m_rowBytes, m_packedBand.data(), size_t(m_rowBytes));
        }
        return m_frame.data();
    }

private:
    Mode m_mode;
    bool m_v210;
    uint64_t m_rowBytes;
    int m_bandTop = 0;
    std::vector<uint8_t> m_barRow;
    std::vector<uint8_t> m_frame;
    Row m_bandRow;
    std::vector<uint8_t> m_packedBand;
    std::vector<uint8_t> m_black;
};

// Keeps the stream at the standard's rate while the card sends no frames
// (some cards send none without a signal): after three frame times with
// nothing, black frames with silence go out in real time until frames come
// again. ffmpeg reads the stream at a constant rate, so a gap left empty
// would shorten the recording and put the sound out of step.
class GapFill {
public:
    using Clock = std::chrono::steady_clock;

    GapFill(const Mode& mode, bool v210)
        : m_frameTime(std::chrono::nanoseconds(int64_t(std::llround(1e9 * mode.rateDen / mode.rateNum))))
        , m_black(blackFrame(mode, v210))
        , m_lastOut(Clock::now()) {}

    // a frame from the card went out now
    void sent(Clock::time_point now) {
        if (m_stalled) {
            note("frames from the card again (" + std::to_string(m_gapFrames) + " black frames filled the gap)");
            m_stalled = false;
            m_gapFrames = 0;
        }
        m_lastOut = now;
    }

    // how many black frames are due by now: none while frames come
    int64_t due(Clock::time_point now) {
        const auto idle = now - m_lastOut;
        if (!m_stalled && idle < 3 * m_frameTime) {
            return 0;
        }
        const int64_t count = int64_t(idle / m_frameTime);
        if (count <= 0) {
            return 0;
        }
        if (!m_stalled) {
            note("no frames from the card: black frames with silence fill the gap");
            m_stalled = true;
        }
        m_lastOut += count * m_frameTime;
        m_gapFrames += count;
        m_total += count;
        return count;
    }

    const uint8_t* black() const { return m_black.data(); }
    int64_t total() const { return m_total; }

private:
    const Clock::duration m_frameTime;
    const std::vector<uint8_t> m_black;
    Clock::time_point m_lastOut;
    bool m_stalled = false;
    int64_t m_gapFrames = 0;
    int64_t m_total = 0;
};

// the closing line the shell backend reads for its report
void noteEnd(long long written, long long repeated, long long black) {
    note("end: " + std::to_string(written) + " frames, " + std::to_string(repeated) + " repeated (dropped by the card), "
         + std::to_string(black) + " black (no frames from the card)");
}

// ----------------------------------------------------------------- inputs

struct InputChoice {
    NTV2InputSource source = NTV2_INPUTSOURCE_INVALID;
    std::string analog;   // composite, svideo, component; empty for SDI / HDMI
    std::string name;
};

// "SDI1", "SDI 1" (vrecord's AJA_VIDEO_INPUT_CHOICE), "sdi" (= SDI1),
// "HDMI 2", "Composite", "S-Video", "Component"
bool parseInput(const std::string& text, InputChoice* choice) {
    std::string folded;
    for (const char c : lower(trim(text))) {
        if (c != ' ') {
            folded += c;
        }
    }
    const auto numbered = [&](const char* prefix, int count, NTV2IOKinds kind) {
        const size_t length = std::strlen(prefix);
        if (folded.compare(0, length, prefix) != 0 || folded.size() > length + 1) {
            return false;
        }
        const int n = folded.size() == length ? 1 : folded[length] - '0';
        if (n < 1 || n > count) {
            return false;
        }
        choice->source = ::NTV2ChannelToInputSource(NTV2Channel(n - 1), kind);
        choice->name = std::string(prefix == std::string("sdi") ? "SDI" : "HDMI") + char('0' + n);
        return true;
    };
    if (numbered("sdi", 8, NTV2_IOKINDS_SDI) || numbered("hdmi", 4, NTV2_IOKINDS_HDMI)) {
        return true;
    }
    if (folded == "composite" || folded == "svideo" || folded == "s-video" || folded == "component" || folded == "analog"
        || folded == "analog1") {
        choice->source = NTV2_INPUTSOURCE_ANALOG1;
        choice->analog = folded == "s-video" ? "svideo" : folded.rfind("analog", 0) == 0 ? "composite" : folded;
        choice->name = choice->analog;
        return true;
    }
    return false;
}

// --------------------------------------------------------- simulated card

std::string simInputCode() {
    if (const char* file = std::getenv("VRECORD_AJA_SIM_STANDARD_FILE")) {
        std::ifstream in(file);
        std::string line;
        if (in && std::getline(in, line) && !trim(line).empty()) {
            return trim(line);
        }
    }
    if (const char* code = std::getenv("VRECORD_AJA_SIM_STANDARD")) {
        if (!trim(code).empty()) {
            return trim(code);
        }
    }
    return "ntsc";
}

// what the simulated input carries: a mode code, "none" or "unsupported"
std::string simDetect() {
    const std::string code = simInputCode();
    if (lower(code) == "none") {
        return "none";
    }
    const Mode* mode = modeForCode(code);
    return mode ? mode->code : "unsupported";
}

bool waitForSignal(const Options& options, const std::string& inputName, const std::function<std::string()>& detect,
                   std::string* detected) {
    const auto start = std::chrono::steady_clock::now();
    bool announced = false;
    while (!quitRequested()) {
        *detected = detect();
        if (*detected != "none") {
            return true;
        }
        if (!announced) {
            note("input none");
            note("waiting for a signal on " + inputName);
            announced = true;
        }
        if (options.wait >= 0
            && std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= options.wait) {
            note("error: no signal on " + inputName);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

int captureSim(const Options& options, FILE* out, FILE* timecodeLog) {
    const bool v210 = options.pixelFormat == "v210";
    InputChoice input;
    if (!parseInput(options.input, &input)) {
        note("error: unknown input " + options.input + " (SDI1..SDI8, HDMI1..HDMI4, composite, svideo, component)");
        return 1;
    }
    note("card Simulated AJA card, serial SIM00001, driver simulated");
    std::string detected = simDetect();
    const Mode* mode = nullptr;
    if (lower(options.standard) == "auto") {
        if (detected == "none" && !waitForSignal(options, input.name, simDetect, &detected)) {
            return quitRequested() ? 0 : 2;
        }
        mode = modeForCode(detected);
        if (!mode) {
            note("input unsupported");
            note("error: the simulated input carries " + simInputCode() + ", which vrecord-aja cannot capture");
            return 1;
        }
    } else {
        mode = modeForCode(options.standard);
        if (!mode) {
            note(std::string("error: ") + (isUhdCode(options.standard) ? "UHD / 4K capture from AJA cards is not supported yet"
                                                                       : "unknown standard " + options.standard));
            return 1;
        }
    }
    note("input " + detected);
    const int channels = options.audio == "none" ? 0 : options.channels;
    note(std::string("capturing simulated card, ") + input.name + ", " + mode->code + " " + std::to_string(mode->width) + "x"
         + std::to_string(mode->height) + ", " + (v210 ? "10-bit v210" : "8-bit uyvy") + ", " + std::to_string(channels)
         + " ch audio");

    SimPicture picture(*mode, v210);
    StreamOut stream(out, *mode, v210, channels, timecodeLog);
    GapFill gap(*mode, v210);
    std::vector<int32_t> audio(size_t(std::max(1, channels)) * 2100);
    const std::vector<int32_t> silence(audio.size(), 0);
    std::vector<double> phase(size_t(std::max(1, channels)), 0.0);
    const bool fast = std::getenv("VRECORD_AJA_SIM_FAST") != nullptr;
    const auto start = std::chrono::steady_clock::now();
    auto lastCheck = start;
    auto lastStats = start;
    const int fps = (mode->rateNum + mode->rateDen - 1) / mode->rateDen;
    const bool drop = mode->rateDen == 1001 && (fps == 30 || fps == 60);
    const auto wanted = [&] { return options.frames < 0 || stream.written() < options.frames; };
    int64_t frameIndex = 0;
    // tick: the simulated card's frame times (the deck's timecode and the
    // moving block run with them, with or without a signal)
    for (int64_t tick = 0; !quitRequested() && wanted(); ++tick) {
        if (!fast) {
            std::this_thread::sleep_until(start + std::chrono::nanoseconds(int64_t(double(tick) * 1e9 * mode->rateDen / mode->rateNum)));
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - lastCheck >= std::chrono::seconds(1)) {
            lastCheck = now;
            const std::string current = simDetect();
            if (current != detected) {
                detected = current;
                note("input " + detected);
            }
        }
        if (detected == "none") {
            // no signal: the simulated card sends no frames (as some cards
            // do), so the gap fill keeps the stream going
            bool gone = false;
            for (int64_t due = gap.due(now); due > 0 && !gone && wanted(); --due) {
                const size_t bytes = size_t(samplesInFrame(frameIndex, *mode)) * size_t(channels) * sizeof(int32_t);
                gone = !stream.frame(frameIndex, gap.black(), reinterpret_cast<const uint8_t*>(silence.data()), bytes, std::string());
                ++frameIndex;
            }
            if (gone) {
                break;   // the reader is gone
            }
            continue;
        }
        const bool locked = detected == mode->code;
        const uint8_t* video = picture.render(tick, locked);
        const int samples = samplesInFrame(frameIndex, *mode);
        for (int s = 0; s < samples; ++s) {
            for (int c = 0; c < channels; ++c) {
                const double frequency = (c % 2) ? 880.0 : 440.0;
                const double value = locked ? std::sin(phase[size_t(c)]) / 8.0 : 0.0;
                phase[size_t(c)] += 2 * kPi * frequency / 48000.0;
                if (phase[size_t(c)] > 2 * kPi) {
                    phase[size_t(c)] -= 2 * kPi;
                }
                // 24-bit audio in the top of a 32-bit word, as the card delivers it
                audio[size_t(s) * size_t(channels) + size_t(c)] = int32_t(uint32_t(int32_t(std::lround(value * 8388607.0))) << 8);
            }
        }
        // the timecode a deck would send: 01:00:00:00 at the first frame
        std::string timecode;
        if (options.timecode != "none") {
            int64_t count = tick;
            if (drop) {
                const int dropped = fps == 30 ? 2 : 4;
                const int64_t perTen = int64_t(fps) * 600 - dropped * 9;
                const int64_t perMinute = int64_t(fps) * 60 - dropped;
                count += perTen * 6;   // 01:00:00;00
                const int64_t tens = count / perTen;
                const int64_t rest = count % perTen;
                count += dropped * 9 * tens + (rest > dropped ? dropped * ((rest - dropped) / perMinute) : 0);
            } else {
                count += int64_t(fps) * 3600;
            }
            timecode = timecodeString(int(count / (int64_t(fps) * 3600)) % 24, int(count / (int64_t(fps) * 60) % 60),
                                      int(count / fps % 60), int(count % fps), drop);
        }
        if (!stream.frame(frameIndex, video, reinterpret_cast<const uint8_t*>(audio.data()),
                          size_t(samples) * size_t(channels) * sizeof(int32_t), timecode)) {
            break;   // the reader is gone
        }
        ++frameIndex;
        gap.sent(now);
        if (options.statsInterval > 0 && now - lastStats >= std::chrono::duration<double>(options.statsInterval)) {
            lastStats = now;
            note("frames " + std::to_string(stream.written()) + " dropped 0");
        }
    }
    noteEnd(stream.written(), 0, gap.total());
    return 0;
}

// ------------------------------------------------------------- real cards

struct FormatMap {
    NTV2VideoFormat format;
    const char* code;
};

// the card's formats vrecord records; the first entry of a code is the one
// set when the input carries another (or none)
const FormatMap kFormats[] = {
    {NTV2_FORMAT_525_5994, "ntsc"}, {NTV2_FORMAT_625_5000, "pal"},
    {NTV2_FORMAT_1080p_2398, "23ps"}, {NTV2_FORMAT_1080psf_2398, "23ps"},
    {NTV2_FORMAT_1080p_2400, "24ps"}, {NTV2_FORMAT_1080psf_2400, "24ps"},
    {NTV2_FORMAT_1080p_2500, "Hp25"}, {NTV2_FORMAT_1080psf_2500_2, "Hp25"},
    {NTV2_FORMAT_1080p_2997, "Hp29"}, {NTV2_FORMAT_1080psf_2997_2, "Hp29"},
    {NTV2_FORMAT_1080p_3000, "Hp30"}, {NTV2_FORMAT_1080psf_3000_2, "Hp30"},
    {NTV2_FORMAT_1080i_5000, "Hi50"}, {NTV2_FORMAT_1080i_5994, "Hi59"}, {NTV2_FORMAT_1080i_6000, "Hi60"},
    {NTV2_FORMAT_1080p_5000_A, "Hp50"}, {NTV2_FORMAT_1080p_5000_B, "Hp50"},
    {NTV2_FORMAT_1080p_5994_A, "Hp59"}, {NTV2_FORMAT_1080p_5994_B, "Hp59"},
    {NTV2_FORMAT_1080p_6000_A, "Hp60"}, {NTV2_FORMAT_1080p_6000_B, "Hp60"},
    {NTV2_FORMAT_720p_5000, "hp50"}, {NTV2_FORMAT_720p_5994, "hp59"}, {NTV2_FORMAT_720p_6000, "hp60"},
    {NTV2_FORMAT_1080p_2K_2398, "2d23"}, {NTV2_FORMAT_1080psf_2K_2398, "2d23"},
    {NTV2_FORMAT_1080p_2K_2400, "2d24"}, {NTV2_FORMAT_1080psf_2K_2400, "2d24"},
    {NTV2_FORMAT_1080p_2K_2500, "2d25"}, {NTV2_FORMAT_1080psf_2K_2500, "2d25"},
    {NTV2_FORMAT_1080p_2K_2997, "2d29"}, {NTV2_FORMAT_1080p_2K_3000, "2d30"},
    {NTV2_FORMAT_1080p_2K_5000_A, "2d50"}, {NTV2_FORMAT_1080p_2K_5000_B, "2d50"},
    {NTV2_FORMAT_1080p_2K_5994_A, "2d59"}, {NTV2_FORMAT_1080p_2K_5994_B, "2d59"},
    {NTV2_FORMAT_1080p_2K_6000_A, "2d60"}, {NTV2_FORMAT_1080p_2K_6000_B, "2d60"},
};

const char* codeForFormat(NTV2VideoFormat format) {
    for (const FormatMap& entry : kFormats) {
        if (entry.format == format) {
            return entry.code;
        }
    }
    return nullptr;
}

NTV2VideoFormat formatForCode(const char* code) {
    for (const FormatMap& entry : kFormats) {
        if (std::strcmp(entry.code, code) == 0) {
            return entry.format;
        }
    }
    return NTV2_FORMAT_UNKNOWN;
}

std::string detectedCode(NTV2VideoFormat format) {
    if (format == NTV2_FORMAT_UNKNOWN) {
        return "none";
    }
    const char* code = codeForFormat(format);
    return code ? code : "unsupported";
}

// the analog decoder's mode for the input type and standard (NTSC: 7.5 IRE
// setup or none; component: SMPTE or Betacam levels)
bool adcModeFor(const InputChoice& input, const Options& options, const std::string& code, NTV2LSVideoADCMode* mode) {
    const bool japan = trim(options.setup) == "0";
    const bool beta = options.component == "beta" || options.component == "betacam";
    if (code == "ntsc") {
        if (input.analog == "composite") *mode = japan ? NTV2_480iADCCompositeJapan : NTV2_480iADCCompositeUS;
        else if (input.analog == "svideo") *mode = japan ? NTV2_480iADCSVideoJapan : NTV2_480iADCSVideoUS;
        else *mode = beta ? (japan ? NTV2_480iADCComponentBetaJapan : NTV2_480iADCComponentBeta)
                          : (japan ? NTV2_480iADCComponentSMPTEJapan : NTV2_480iADCComponentSMPTE);
        return true;
    }
    if (code == "pal") {
        if (input.analog == "composite") *mode = NTV2_576iADCComposite;
        else if (input.analog == "svideo") *mode = NTV2_576iADCSVideo;
        else *mode = beta ? NTV2_576iADCComponentBeta : NTV2_576iADCComponentSMPTE;
        return true;
    }
    if (input.analog != "component") {
        return false;
    }
    // HD over analog component
    if (code == "hp59" || code == "hp60") *mode = NTV2_720p_60;
    else if (code == "hp50") *mode = NTV2_720p_50;
    else if (code == "Hi59" || code == "Hi60") *mode = NTV2_1080i_30;
    else if (code == "Hi50") *mode = NTV2_1080i_25;
    else if (code == "23ps" || code == "24ps") *mode = NTV2_1080pSF24;
    else return false;
    return true;
}

class CardSession {
public:
    CardSession(CNTV2Card& card, const InputChoice& input, const Options& options)
        : m_card(card), m_input(input), m_options(options) {}

    // what the input carries now (analog: tries the decoder at 525, then 625)
    NTV2VideoFormat readFormat(bool adjustAnalog) {
        if (m_input.source != NTV2_INPUTSOURCE_ANALOG1) {
            return m_card.GetInputVideoFormat(m_input.source);
        }
        if (m_input.analog != "component") {
            const NTV2VideoFormat composite = m_card.GetAnalogCompositeInputVideoFormat();
            if (composite != NTV2_FORMAT_UNKNOWN) {
                if (adjustAnalog) {
                    setAnalogMode(detectedCode(composite));
                }
                return composite;
            }
        }
        NTV2VideoFormat format = m_card.GetAnalogInputVideoFormat();
        if (format != NTV2_FORMAT_UNKNOWN || !adjustAnalog) {
            return format;
        }
        for (const char* code : {"ntsc", "pal"}) {
            if (!setAnalogMode(code)) {
                continue;
            }
            m_card.WaitForInputVerticalInterrupt(m_channel, 12);
            format = m_card.GetAnalogInputVideoFormat();
            if (format != NTV2_FORMAT_UNKNOWN) {
                return format;
            }
        }
        return NTV2_FORMAT_UNKNOWN;
    }

    bool setAnalogMode(const std::string& code) {
        NTV2LSVideoADCMode mode;
        if (m_input.source != NTV2_INPUTSOURCE_ANALOG1 || !adcModeFor(m_input, m_options, code, &mode)) {
            return false;
        }
        return m_card.SetAnalogInputADCMode(mode);
    }

    void openInput(NTV2Channel channel) {
        m_channel = channel;
        m_card.EnableChannel(channel);
        m_card.EnableInputInterrupt(channel);
        m_card.SubscribeInputVerticalEvent(channel);
        m_card.SubscribeOutputVerticalEvent(NTV2_CHANNEL1);
        if (m_card.features().HasBiDirectionalSDI() && NTV2_INPUT_SOURCE_IS_SDI(m_input.source)) {
            // bidirectional connectors receive (as the AJA capture demo sets them)
            m_card.SetSDITransmitEnable(channel, false);
            m_card.WaitForOutputVerticalInterrupt(NTV2_CHANNEL1, 10);
        }
    }

    void closeInput() {
        m_card.UnsubscribeInputVerticalEvent(m_channel);
        m_card.UnsubscribeOutputVerticalEvent(NTV2_CHANNEL1);
    }

    NTV2Channel channel() const { return m_channel; }

private:
    CNTV2Card& m_card;
    InputChoice m_input;
    Options m_options;
    NTV2Channel m_channel = NTV2_CHANNEL1;
};

bool openCard(const std::string& device, CNTV2Card* card) {
    if (!CNTV2DeviceScanner::GetFirstDeviceFromArgument(trim(device), *card)) {
        note("error: no AJA card \"" + device + "\" (is the AJA driver installed and the card connected?)");
        return false;
    }
    if (!card->IsDeviceReady(false)) {
        note("error: " + card->GetDisplayName() + " is not ready");
        return false;
    }
    return true;
}

NTV2Channel channelFor(CNTV2Card& card, NTV2InputSource source) {
    NTV2Channel channel = ::NTV2InputSourceToChannel(source);
    if (!NTV2_IS_VALID_CHANNEL(channel) || UWord(channel) >= card.features().GetNumFrameStores()) {
        channel = NTV2_CHANNEL1;
    }
    return channel;
}

// SMPTE 12M time address in an RP188 value; above 30 frames a second the
// field mark gives the low bit of the frame number
std::string rp188String(const NTV2_RP188& value, const Mode& mode) {
    const ULWord lo = value.fLo;
    const ULWord hi = value.fHi;
    int frames = int((lo & 0xF) + ((lo >> 8) & 0x3) * 10);
    const bool drop = (lo >> 10) & 1;
    const int seconds = int(((lo >> 16) & 0xF) + ((lo >> 24) & 0x7) * 10);
    const int minutes = int((hi & 0xF) + ((hi >> 8) & 0x7) * 10);
    const int hours = int(((hi >> 16) & 0xF) + ((hi >> 24) & 0x3) * 10);
    const double fps = double(mode.rateNum) / mode.rateDen;
    if (fps > 31) {
        const bool fieldMark = mode.rateNum % 25 == 0 ? (hi >> 27) & 1 : (lo >> 27) & 1;
        frames = frames * 2 + (fieldMark ? 1 : 0);
    }
    return timecodeString(hours, minutes, seconds, frames, drop);
}

std::string pickTimecode(const NTV2TimeCodes& codes, const InputChoice& input, const std::string& preference, const Mode& mode) {
    if (preference == "none") {
        return {};
    }
    std::vector<NTV2TCIndex> order;
    if (NTV2_INPUT_SOURCE_IS_SDI(input.source)) {
        const NTV2Channel sdi = ::NTV2InputSourceToChannel(input.source);
        const NTV2TCIndex vitc = ::NTV2ChannelToTimecodeIndex(sdi, false, false);
        const NTV2TCIndex ltc = ::NTV2ChannelToTimecodeIndex(sdi, true, false);
        const NTV2TCIndex vitc2 = ::NTV2ChannelToTimecodeIndex(sdi, false, true);
        if (preference == "vitc") order = {vitc};
        else if (preference == "ltc") order = {ltc, NTV2_TCINDEX_LTC1};
        else if (preference == "vitc2") order = {vitc2};
        else order = {vitc, ltc, vitc2, NTV2_TCINDEX_LTC1};
    } else if (preference == "auto" || preference == "ltc") {
        order = {NTV2_TCINDEX_LTC1};   // the card's analog LTC input
    }
    for (const NTV2TCIndex index : order) {
        const auto found = codes.find(index);
        if (found != codes.end() && found->second.IsValid()) {
            return rp188String(found->second, mode);
        }
    }
    return {};
}

int captureCard(const Options& options, FILE* out, FILE* timecodeLog) {
    InputChoice input;
    if (!parseInput(options.input, &input)) {
        note("error: unknown input " + options.input + " (SDI1..SDI8, HDMI1..HDMI4, composite, svideo, component)");
        return 1;
    }
    CNTV2Card card;
    if (!openCard(options.device, &card)) {
        return 1;
    }
    const std::string cardName = card.GetDisplayName();
    if (!card.features().CanDoCapture()) {
        note("error: " + cardName + " has no inputs (playback only)");
        return 1;
    }
    std::string serial;
    card.GetSerialNumberString(serial);
    // (the capture log keeps it: which card, which driver)
    note("card " + cardName + ", serial " + (trim(serial).empty() ? std::string("unknown") : trim(serial)) + ", driver "
         + card.GetDriverVersionString());
    if (!card.features().CanDoInputSource(input.source)) {
        note("error: " + cardName + " has no " + input.name + " input");
        return 1;
    }
    const bool v210 = options.pixelFormat == "v210";
    const NTV2PixelFormat pixelFormat = v210 ? NTV2_FBF_10BIT_YCBCR : NTV2_FBF_8BIT_YCBCR;
    if (!card.features().CanDoFrameBufferFormat(pixelFormat)) {
        note("error: " + cardName + " cannot capture " + options.pixelFormat);
        return 1;
    }

    ULWord ownerCode = 0;
    int32_t ownerPid = 0;
    card.CNTV2DriverInterface::GetStreamingApplication(ownerCode, ownerPid);   // (the Linux class's own is deprecated)
    if (!card.AcquireStreamForApplication(kAppSignature, int32_t(AJAProcess::GetPid()))) {
        note("error: " + cardName + " is in use by another application (process " + std::to_string(ownerPid) + ")");
        return 1;
    }
    NTV2TaskMode savedTaskMode = NTV2_OEM_TASKS;
    card.GetTaskMode(savedTaskMode);
    card.SetTaskMode(NTV2_OEM_TASKS);   // AJA's retail services keep out while we run
    if (card.features().CanDoMultiFormat()) {
        card.SetMultiFormatMode(false);
    }

    const NTV2Channel channel = channelFor(card, input.source);
    CardSession session(card, input, options);
    session.openInput(channel);
    struct Cleanup {
        CNTV2Card& card;
        CardSession& session;
        NTV2Channel channel;
        NTV2TaskMode taskMode;
        ~Cleanup() {
            card.AutoCirculateStop(channel);
            session.closeInput();
            card.ReleaseStreamForApplication(kAppSignature, int32_t(AJAProcess::GetPid()));
            card.SetTaskMode(taskMode);
        }
    } cleanup{card, session, channel, savedTaskMode};

    // the standard: the input's (auto) or the one asked for
    NTV2VideoFormat inputFormat = session.readFormat(true);
    std::string detected = detectedCode(inputFormat);
    const Mode* mode = nullptr;
    NTV2VideoFormat format = NTV2_FORMAT_UNKNOWN;
    if (lower(options.standard) == "auto") {
        if (detected == "none") {
            const auto detect = [&] {
                inputFormat = session.readFormat(true);
                return detectedCode(inputFormat);
            };
            if (!waitForSignal(options, input.name, detect, &detected)) {
                return quitRequested() ? 0 : 2;
            }
        }
        if (detected == "unsupported") {
            note("input unsupported");
            note("error: " + input.name + " carries " + ::NTV2VideoFormatToString(inputFormat, true)
                 + ", which vrecord-aja cannot capture (UHD / 4K is not supported yet)");
            return 1;
        }
        mode = modeForCode(detected);
        format = inputFormat;
    } else {
        mode = modeForCode(options.standard);
        if (!mode) {
            note(std::string("error: ") + (isUhdCode(options.standard) ? "UHD / 4K capture from AJA cards is not supported yet"
                                                                       : "unknown standard " + options.standard));
            return 1;
        }
        // the input's own variant of the format (PsF, 3G level B) when it
        // matches, else the plain one
        format = detected == mode->code ? inputFormat : formatForCode(mode->code);
        if (detected != mode->code) {
            note(detected == "none" ? std::string("no signal on ") + input.name + " yet: capturing " + mode->code
                                    : input.name + " carries " + detected + ": capturing " + mode->code + " as asked");
        }
        if (input.source == NTV2_INPUTSOURCE_ANALOG1) {
            session.setAnalogMode(mode->code);
        }
    }
    note("input " + detected);
    if (!mode || format == NTV2_FORMAT_UNKNOWN) {
        note("error: no format for the standard");
        return 1;
    }
    if (!card.features().CanDoVideoFormat(format)) {
        note("error: " + cardName + " cannot capture " + ::NTV2VideoFormatToString(format, true));
        return 1;
    }

    card.SetReference(NTV2_REFERENCE_FREERUN);
    card.SetVideoFormat(format, false, false, channel);
    card.SetVANCMode(NTV2_VANCMODE_OFF, channel);
    card.SetFrameBufferFormat(channel, pixelFormat);

    // route the input to the frame store (an RGB HDMI input through a
    // colour converter)
    bool rgbInput = false;
    if (NTV2_INPUT_SOURCE_IS_HDMI(input.source)) {
        NTV2LHIHDMIColorSpace colour = NTV2_LHIHDMIColorSpaceYCbCr;
        card.GetHDMIInputColor(colour, ::NTV2InputSourceToChannel(input.source));
        rgbInput = colour == NTV2_LHIHDMIColorSpaceRGB;
    }
    NTV2XptConnections connections;
    const NTV2InputXptID frameStoreInput = ::GetFrameStoreInputXptFromChannel(channel);
    const NTV2OutputXptID inputOutput = ::GetInputSourceOutputXpt(input.source, false, rgbInput);
    if (rgbInput) {
        connections.insert(NTV2Connection(frameStoreInput, ::GetCSCOutputXptFromChannel(channel, false, false)));
        connections.insert(NTV2Connection(::GetCSCInputXptFromChannel(channel), inputOutput));
    } else {
        connections.insert(NTV2Connection(frameStoreInput, inputOutput));
    }
    if (!card.ApplySignalRoute(connections, true)) {
        note("error: could not route " + input.name + " on " + cardName);
        return 1;
    }

    // audio: the source follows the input unless chosen (SDI embedded, HDMI,
    // analog), 48 kHz, every channel the audio system has
    int channels = options.audio == "none" ? 0 : options.channels;
    const NTV2AudioSystem audioSystem = NTV2_AUDIOSYSTEM_1;
    const UWord cardChannels = card.features().GetMaxAudioChannels();
    if (channels > 0) {
        NTV2AudioSource source = NTV2_AUDIO_EMBEDDED;
        if (options.audio == "aes") source = NTV2_AUDIO_AES;
        else if (options.audio == "analog") source = NTV2_AUDIO_ANALOG;
        else if (options.audio == "hdmi") source = NTV2_AUDIO_HDMI;
        else if (options.audio == "embedded") source = NTV2_AUDIO_EMBEDDED;
        else if (NTV2_INPUT_SOURCE_IS_HDMI(input.source)) source = NTV2_AUDIO_HDMI;
        else if (input.source == NTV2_INPUTSOURCE_ANALOG1) source = NTV2_AUDIO_ANALOG;
        card.SetAudioSystemInputSource(audioSystem, source, ::NTV2InputSourceToEmbeddedAudioInput(input.source));
        card.SetNumberAudioChannels(cardChannels, audioSystem);
        card.SetAudioRate(NTV2_AUDIO_48K, audioSystem);
        card.SetAudioBufferSize(NTV2_AUDIO_BUFFER_SIZE_4MB, audioSystem);
        card.SetAudioLoopBack(NTV2_AUDIO_LOOPBACK_OFF, audioSystem);
        if (channels > int(cardChannels)) {
            note("the card's audio system has " + std::to_string(cardChannels) + " channels: capturing those");
            channels = int(cardChannels);
        }
    }

    const NTV2FormatDescriptor descriptor(format, pixelFormat);
    const uint64_t rowBytes = rowBytesFor(*mode, v210);
    const ULWord cardRowBytes = descriptor.GetBytesPerRow();
    if (descriptor.GetFullRasterHeight() != ULWord(mode->height) || cardRowBytes < rowBytes) {
        note("error: unexpected frame layout from the card (" + std::to_string(cardRowBytes) + " bytes x "
             + std::to_string(descriptor.GetFullRasterHeight()) + " lines)");
        return 1;
    }
    NTV2Buffer videoBuffer;
    NTV2Buffer audioBuffer;
    videoBuffer.Allocate(descriptor.GetVideoWriteSize(), true);
    audioBuffer.Allocate(kAudioBufferBytes, true);
    std::vector<uint8_t> packed(cardRowBytes != rowBytes ? size_t(rowBytes) * size_t(mode->height) : 0);
    std::vector<uint8_t> audioOut(kAudioBufferBytes);
    std::vector<uint8_t> silent;

    card.AutoCirculateStop(channel);
    if (!card.AutoCirculateInitForInput(channel, 7, channels > 0 ? audioSystem : NTV2_AUDIOSYSTEM_INVALID, AUTOCIRCULATE_WITH_RP188)
        || !card.AutoCirculateStart(channel)) {
        note("error: could not start the capture on " + cardName);
        return 1;
    }
    note("capturing " + cardName + ", " + input.name + ", " + mode->code + " (" + ::NTV2VideoFormatToString(format, true) + "), "
         + (v210 ? "10-bit v210" : "8-bit uyvy") + ", " + std::to_string(channels) + " ch audio");

    StreamOut stream(out, *mode, v210, channels, timecodeLog);
    GapFill gap(*mode, v210);
    AUTOCIRCULATE_TRANSFER transfer;
    int64_t frameIndex = 0;
    int64_t repeated = 0;
    ULWord lastDropped = 0;
    bool dropBaseline = false;
    auto lastCheck = std::chrono::steady_clock::now();
    auto lastStats = lastCheck;
    while (!quitRequested() && (options.frames < 0 || stream.written() < options.frames)) {
        AUTOCIRCULATE_STATUS status;
        card.AutoCirculateGetStatus(channel, status);
        const auto now = std::chrono::steady_clock::now();
        if (now - lastCheck >= std::chrono::milliseconds(500)) {
            lastCheck = now;
            const std::string current = detectedCode(session.readFormat(false));
            if (current != detected) {
                detected = current;
                note("input " + detected);
            }
        }
        if (!status.IsRunning() || !status.HasAvailableInputFrame()) {
            // nothing from the card (none waiting in its buffer either):
            // after three frame times the gap fill keeps the stream going
            bool readerGone = false;
            for (int64_t due = gap.due(now); due > 0 && !readerGone && (options.frames < 0 || stream.written() < options.frames); --due) {
                const size_t silence = size_t(samplesInFrame(frameIndex, *mode)) * size_t(channels) * sizeof(int32_t);
                if (silent.size() < silence) {
                    silent.assign(silence, 0);
                }
                readerGone = !stream.frame(frameIndex, gap.black(), silent.data(), channels > 0 ? silence : 0, std::string());
                ++frameIndex;
            }
            if (readerGone) {
                break;   // the reader is gone
            }
            // (no input: the wait can end at once - never spin on it)
            if (!card.WaitForInputVerticalInterrupt(channel)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            continue;
        }
        transfer.SetVideoBuffer(reinterpret_cast<ULWord*>(videoBuffer.GetHostPointer()), ULWord(videoBuffer.GetByteCount()));
        if (channels > 0) {
            transfer.SetAudioBuffer(reinterpret_cast<ULWord*>(audioBuffer.GetHostPointer()), ULWord(audioBuffer.GetByteCount()));
        }
        if (!card.AutoCirculateTransfer(channel, transfer)) {
            continue;
        }
        // frames the card had to drop: the stream stays at a constant rate
        // (ffmpeg reads it with the standard's exact rate) - this frame
        // stands in for them, with silence, so the sound stays in step
        const ULWord dropped = status.GetDroppedFrameCount();
        int64_t fill = 0;
        if (!dropBaseline) {
            lastDropped = dropped;
            dropBaseline = true;
        } else if (dropped > lastDropped) {
            fill = int64_t(dropped - lastDropped);
            note("the card dropped " + std::to_string(fill) + " frame(s): repeated in the stream");
            lastDropped = dropped;
            fill = std::min<int64_t>(fill, int64_t(10) * mode->rateNum / mode->rateDen);
        }
        const uint8_t* video = static_cast<const uint8_t*>(videoBuffer.GetHostPointer());
        if (!packed.empty()) {
            for (int line = 0; line < mode->height; ++line) {
                std::memcpy(packed.data() + size_t(line) * rowBytes, video + size_t(line) * cardRowBytes, size_t(rowBytes));
            }
            video = packed.data();
        }
        size_t audioBytes = 0;
        if (channels > 0 && cardChannels > 0) {
            // the first `channels` of the audio system's interleaved samples
            const auto* samples = static_cast<const int32_t*>(audioBuffer.GetHostPointer());
            const size_t count = transfer.GetCapturedAudioByteCount() / (sizeof(int32_t) * cardChannels);
            auto* outSamples = reinterpret_cast<int32_t*>(audioOut.data());
            for (size_t s = 0; s < count; ++s) {
                for (int c = 0; c < channels; ++c) {
                    outSamples[s * size_t(channels) + size_t(c)] = samples[s * cardChannels + size_t(c)];
                }
            }
            audioBytes = count * size_t(channels) * sizeof(int32_t);
        }
        NTV2TimeCodes codes;
        transfer.GetInputTimeCodes(codes, ::NTV2InputSourceToChannel(input.source), true);
        const std::string timecode = pickTimecode(codes, input, options.timecode, *mode);
        bool readerGone = false;
        for (int64_t gap = 0; gap < fill && !readerGone; ++gap) {
            const size_t silence = size_t(samplesInFrame(frameIndex, *mode)) * size_t(channels) * sizeof(int32_t);
            if (silent.size() < silence) {
                silent.assign(silence, 0);
            }
            readerGone = !stream.frame(frameIndex, video, silent.data(), channels > 0 ? silence : 0, std::string());
            ++frameIndex;
            ++repeated;
        }
        if (readerGone || !stream.frame(frameIndex, video, audioOut.data(), audioBytes, timecode)) {
            break;   // the reader is gone
        }
        ++frameIndex;
        gap.sent(std::chrono::steady_clock::now());
        if (options.statsInterval > 0 && now - lastStats >= std::chrono::duration<double>(options.statsInterval)) {
            lastStats = now;
            note("frames " + std::to_string(stream.written()) + " dropped " + std::to_string(dropped) + " buffer "
                 + std::to_string(status.GetBufferLevel()));
        }
    }
    noteEnd(stream.written(), repeated, gap.total());
    return 0;
}

int detectCard(const Options& options) {
    InputChoice input;
    if (!parseInput(options.input, &input)) {
        note("error: unknown input " + options.input);
        return 1;
    }
    CNTV2Card card;
    if (!openCard(options.device, &card)) {
        return 1;
    }
    if (!card.features().CanDoInputSource(input.source)) {
        note("error: " + card.GetDisplayName() + " has no " + input.name + " input");
        return 1;
    }
    CardSession session(card, input, options);
    NTV2VideoFormat format = NTV2_FORMAT_UNKNOWN;
    if (input.source == NTV2_INPUTSOURCE_ANALOG1) {
        // the analog decoder is only set when no one is capturing from it
        session.openInput(channelFor(card, input.source));
        format = session.readFormat(true);
        session.closeInput();
    } else {
        format = session.readFormat(false);
    }
    const std::string code = detectedCode(format);
    if (format != NTV2_FORMAT_UNKNOWN) {
        note(input.name + ": " + ::NTV2VideoFormatToString(format, true));
    }
    std::printf("%s\n", code.c_str());
    return 0;
}

// ----------------------------------------------------------------- --list

std::string json(const std::string& text) {
    std::string out = "\"";
    for (const unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof escaped, "\\u%04x", c);
                out += escaped;
            } else {
                out += char(c);
            }
        }
    }
    return out + "\"";
}

std::string jsonList(const std::vector<std::string>& items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) {
        out += (i ? "," : "") + json(items[i]);
    }
    return out + "]";
}

int listCards() {
    std::ostringstream out;
    out << "{\"helper\":" << json(kVersion) << ",\"sdk\":"
        << json(std::to_string(AJA_NTV2_SDK_VERSION_MAJOR) + "." + std::to_string(AJA_NTV2_SDK_VERSION_MINOR) + "."
                + std::to_string(AJA_NTV2_SDK_VERSION_POINT))
        << ",\"devices\":[";
    bool first = true;
    for (ULWord index = 0; index < 16; ++index) {
        CNTV2Card card;
        if (!CNTV2DeviceScanner::GetDeviceAtIndex(index, card)) {
            break;
        }
        std::string serial;
        card.GetSerialNumberString(serial);
        serial = trim(serial);
        std::vector<std::string> inputs;
        for (UWord n = 0; n < 8; ++n) {
            if (card.features().CanDoInputSource(::NTV2ChannelToInputSource(NTV2Channel(n), NTV2_IOKINDS_SDI))) {
                inputs.push_back("SDI" + std::to_string(n + 1));
            }
        }
        for (UWord n = 0; n < 4; ++n) {
            if (card.features().CanDoInputSource(::NTV2ChannelToInputSource(NTV2Channel(n), NTV2_IOKINDS_HDMI))) {
                inputs.push_back("HDMI" + std::to_string(n + 1));
            }
        }
        if (card.features().CanDoInputSource(NTV2_INPUTSOURCE_ANALOG1)) {
            inputs.insert(inputs.end(), {"composite", "svideo", "component"});
        }
        std::vector<std::string> audio;
        if (card.features().GetNumVideoInputs() > 0) {   // SDI inputs
            audio.push_back("embedded");
        }
        if (card.features().GetNumHDMIVideoInputs() > 0) {
            audio.push_back("hdmi");
        }
        if (card.features().GetNumAESAudioInputChannels() > 0) {
            audio.push_back("aes");
        }
        if (card.features().GetNumAnalogAudioInputChannels() > 0) {
            audio.push_back("analog");
        }
        std::vector<std::string> pixelFormats;
        if (card.features().CanDoFrameBufferFormat(NTV2_FBF_10BIT_YCBCR)) pixelFormats.push_back("v210");
        if (card.features().CanDoFrameBufferFormat(NTV2_FBF_8BIT_YCBCR)) pixelFormats.push_back("uyvy");
        out << (first ? "" : ",") << "{\"index\":" << index << ",\"spec\":" << json(serial.empty() ? std::to_string(index) : serial)
            << ",\"name\":" << json(card.GetDisplayName()) << ",\"model\":" << json(card.GetModelName())
            << ",\"serial\":" << json(serial) << ",\"driver\":" << json(card.GetDriverVersionString())
            << ",\"capture\":" << (card.features().CanDoCapture() ? "true" : "false") << ",\"inputs\":" << jsonList(inputs)
            << ",\"audio\":" << jsonList(audio) << ",\"maxChannels\":" << card.features().GetMaxAudioChannels()
            << ",\"pixelFormats\":" << jsonList(pixelFormats) << "}";
        first = false;
    }
    if (const char* simulate = std::getenv("VRECORD_AJA_SIMULATE"); simulate && std::string(simulate) == "1") {
        out << (first ? "" : ",")
            << "{\"index\":-1,\"spec\":\"sim\",\"name\":\"Simulated AJA card\",\"model\":\"Simulated\",\"serial\":\"SIM00001\","
               "\"driver\":\"simulated\",\"capture\":true,\"inputs\":[\"SDI1\",\"SDI2\",\"HDMI1\",\"composite\",\"svideo\",\"component\"],"
               "\"audio\":[\"embedded\",\"hdmi\",\"aes\",\"analog\"],\"maxChannels\":16,\"pixelFormats\":[\"v210\",\"uyvy\"]}";
    }
    out << "]}\n";
    std::fputs(out.str().c_str(), stdout);
    return 0;
}

}   // namespace

int main(int argc, char** argv) {
    Options options;
    std::string error;
    if (!parseOptions(argc, argv, &options, &error)) {
        note("error: " + error);
        return 1;
    }
    if (options.action == "help") {
        usage();
        return 0;
    }
    if (options.action == "version") {
        std::printf("vrecord-aja %s (libajantv2 %d.%d.%d)\n", kVersion, AJA_NTV2_SDK_VERSION_MAJOR, AJA_NTV2_SDK_VERSION_MINOR,
                    AJA_NTV2_SDK_VERSION_POINT);
        return 0;
    }
    if (options.action == "list") {
        return listCards();
    }
    if (options.action == "detect") {
        if (isSimulated(options.device)) {
            std::printf("%s\n", simDetect().c_str());
            return 0;
        }
        return detectCard(options);
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#ifdef _WIN32
    std::signal(SIGBREAK, onSignal);
    quitRequested();   // the main thread's message queue exists from here: WM_CLOSE can be posted to it
#else
    std::signal(SIGPIPE, SIG_IGN);   // a closed pipe ends the capture through the failed write
#endif
    FILE* out = stdout;
    if (options.output != "-") {
        out = std::fopen(options.output.c_str(), "wb");
        if (!out) {
            note("error: cannot write " + options.output);
            return 1;
        }
    } else {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
    }
    std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
    FILE* timecodeLog = nullptr;
    if (!options.timecodeLog.empty()) {
        timecodeLog = std::fopen(options.timecodeLog.c_str(), "w");
        if (!timecodeLog) {
            note("error: cannot write " + options.timecodeLog);
            return 1;
        }
    }
    const int result = isSimulated(options.device) ? captureSim(options, out, timecodeLog) : captureCard(options, out, timecodeLog);
    if (timecodeLog) {
        std::fclose(timecodeLog);
    }
    if (out != stdout) {
        std::fclose(out);
    }
    return result;
}
