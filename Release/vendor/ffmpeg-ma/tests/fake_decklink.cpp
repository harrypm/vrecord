/*
 * A stand-in libDeckLinkAPI.so for testing ffmpeg-ma's DeckLink input without
 * a card (Linux: the SDK's dispatch code dlopens "libDeckLinkAPI.so", so this
 * library is picked up through LD_LIBRARY_PATH).
 *
 * One device, "Fake DeckLink" (handle "fake:0"), with an SD input that
 * carries a test picture and, in its ancillary buffer, every VBI line:
 *
 *   picture row p      U 192, V p & 0xff, Y 160 + ((p >> 8) & 3) * 16
 *   VBI line n         U  64, V n & 0xff, Y 16 + (n >> 8) * 64
 *
 * (8-bit values; the 10-bit formats carry them times four). Modes: PAL
 * (720x576, 25, upper field first), NTSC (720x486, 30000/1001, lower field
 * first) and 1080i50; pixel formats 8-bit YUV, 10-bit YUV, 8-bit BGRA / ARGB.
 *
 * Environment:
 *   FAKE_DECKLINK_SIGNAL      pal (default) or ntsc: what the input carries; a
 *                             frame of another mode has bmdFrameHasNoInputSource
 *                             and a black picture, as a card's
 *   FAKE_DECKLINK_SIGNAL_FRAMES=N   the signal goes after N frames (default:
 *                             it stays)
 *   FAKE_DECKLINK_VANC        all (default): every blanking line;
 *                             gaps: lines 9, 275 and 330 refused;
 *                             empty: an ancillary buffer with no lines;
 *                             none: no ancillary buffer;
 *                             mismatch: the buffer in another pixel format
 *   FAKE_DECKLINK_VANC_10BIT_ONLY=1   says (and acts as) a card that gives VANC
 *                             only with 10-bit capture
 *   FAKE_DECKLINK_REALTIME=1  frames at the mode's rate (default: as fast as
 *                             the callback takes them, 2 ms apart)
 *
 * Build: c++ -std=c++17 -shared -fPIC -I DECKLINK_SDK_INCLUDE fake_decklink.cpp \
 *            -o libDeckLinkAPI.so -lpthread
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "DeckLinkAPI.h"
#include "DeckLinkAPIVersion.h"
#include "DeckLinkAPIVideoInput_v14_2_1.h"
#include "DeckLinkAPIVideoFrame_v14_2_1.h"
#include "DeckLinkAPIMemoryAllocator_v14_2_1.h"

namespace {

bool same_iid(REFIID a, REFIID b) { return memcmp(&a, &b, sizeof(REFIID)) == 0; }

const char *env(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return v && *v ? v : fallback;
}

/* COM boilerplate: one refcount, delete at zero */
template <class Base>
class Com : public Base {
public:
    ULONG AddRef() override { return ++refs_; }
    ULONG Release() override
    {
        ULONG r = --refs_;
        if (!r)
            delete this;
        return r;
    }
    HRESULT QueryInterface(REFIID iid, LPVOID *ppv) override
    {
        if (same_iid(iid, IID_IUnknown)) {
            AddRef();
            *ppv = static_cast<Base *>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

protected:
    virtual ~Com() {}

private:
    std::atomic<ULONG> refs_{1};
};

struct ModeInfo {
    BMDDisplayMode mode;
    const char *name;
    long width, height;
    BMDTimeValue duration;
    BMDTimeScale scale;
    BMDFieldDominance field;
    int lines;   /* 625, 525, 0 (HD: no VBI here) */
};

const ModeInfo kModes[] = {
    { bmdModePAL,        "PAL",     720,  576,  1000, 25000, bmdUpperFieldFirst, 625 },
    { bmdModeNTSC,       "NTSC",    720,  486,  1001, 30000, bmdLowerFieldFirst, 525 },
    { bmdModeHD1080i50,  "1080i50", 1920, 1080, 1000, 25000, bmdUpperFieldFirst, 0 },
};

const ModeInfo *find_mode(BMDDisplayMode m)
{
    for (const ModeInfo &i : kModes)
        if (i.mode == m)
            return &i;
    return nullptr;
}

long row_bytes_for(BMDPixelFormat f, long width)
{
    switch (f) {
    case bmdFormat8BitYUV:  return width * 2;
    case bmdFormat10BitYUV: return ((width + 47) / 48) * 128;
    case bmdFormat8BitBGRA:
    case bmdFormat8BitARGB: return width * 4;
    default:                return 0;
    }
}

/* one row of a single colour, 8-bit values (10-bit formats: times four) */
void fill_row(uint8_t *dst, BMDPixelFormat f, long row_bytes, int u, int y, int v)
{
    if (f == bmdFormat8BitYUV) {
        for (long i = 0; i + 3 < row_bytes; i += 4) {
            dst[i] = (uint8_t)u; dst[i + 1] = (uint8_t)y; dst[i + 2] = (uint8_t)v; dst[i + 3] = (uint8_t)y;
        }
    } else if (f == bmdFormat10BitYUV) {
        const uint32_t U = (uint32_t)u << 2, Y = (uint32_t)y << 2, V = (uint32_t)v << 2;
        const uint32_t w[4] = { U | Y << 10 | V << 20, Y | U << 10 | Y << 20,
                                V | Y << 10 | U << 20, Y | V << 10 | Y << 20 };
        for (long i = 0; i + 15 < row_bytes; i += 16)
            for (int k = 0; k < 4; k++)
                for (int b = 0; b < 4; b++)
                    dst[i + 4 * k + b] = (uint8_t)(w[k] >> (8 * b));
    } else {
        memset(dst, 0x55, row_bytes);
    }
}

/* the picture and the VBI lines of one mode and pixel format, shared by the
 * frames (which may outlive the input) */
struct Content {
    const ModeInfo *mode;
    BMDPixelFormat format;
    long row_bytes;
    std::vector<uint8_t> picture;
    std::vector<std::vector<uint8_t>> line;   /* index: line number; empty: not VBI */

    Content(const ModeInfo *m, BMDPixelFormat f) : mode(m), format(f), row_bytes(row_bytes_for(f, m->width))
    {
        picture.resize((size_t)row_bytes * m->height);
        for (long p = 0; p < m->height; p++)
            fill_row(&picture[(size_t)p * row_bytes], f, row_bytes, 192, 160 + ((p >> 8) & 3) * 16, p & 0xff);
        line.resize(m->lines + 1);
        for (int n = 1; n <= m->lines; n++) {
            bool vbi;
            if (m->lines == 625)
                vbi = !((n >= 23 && n <= 310) || (n >= 336 && n <= 623));
            else
                vbi = !((n >= 21 && n <= 263) || (n >= 283 && n <= 525));
            if (!vbi)
                continue;
            line[n].resize(row_bytes);
            fill_row(line[n].data(), f, row_bytes, 64, 16 + (n >> 8) * 64, n & 0xff);
        }
    }
};

class FakeAncillary : public Com<IDeckLinkVideoFrameAncillary> {
public:
    FakeAncillary(std::shared_ptr<const Content> c, BMDPixelFormat reported, const std::string &vanc)
        : c_(std::move(c)), reported_(reported), vanc_(vanc) {}
    HRESULT GetBufferForVerticalBlankingLine(uint32_t n, void **buffer) override
    {
        *buffer = nullptr;
        if (vanc_ == "empty")
            return E_INVALIDARG;
        if (vanc_ == "gaps" && (n == 9 || n == 275 || n == 330))
            return E_INVALIDARG;
        if (n < 1 || n >= c_->line.size() || c_->line[n].empty())
            return E_INVALIDARG;
        *buffer = (void *)c_->line[n].data();
        return S_OK;
    }
    BMDPixelFormat GetPixelFormat() override { return reported_; }
    BMDDisplayMode GetDisplayMode() override { return c_->mode->mode; }

private:
    std::shared_ptr<const Content> c_;
    BMDPixelFormat reported_;
    std::string vanc_;
};

class FakeFrame : public Com<IDeckLinkVideoInputFrame_v14_2_1> {
public:
    /* a frame owns its bytes, as a card's does (ffmpeg draws its no-signal
     * bars into them) */
    FakeFrame(std::shared_ptr<const Content> c, bool signal, int64_t index)
        : c_(std::move(c)), signal_(signal), index_(index), bytes_(c_->picture)
    {
        if (!signal_)
            for (long p = 0; p < c_->mode->height; p++)
                fill_row(&bytes_[(size_t)p * c_->row_bytes], c_->format, c_->row_bytes, 128, 16, 128);
    }
    long GetWidth() override { return c_->mode->width; }
    long GetHeight() override { return c_->mode->height; }
    long GetRowBytes() override { return c_->row_bytes; }
    BMDPixelFormat GetPixelFormat() override { return c_->format; }
    BMDFrameFlags GetFlags() override { return signal_ ? bmdFrameFlagDefault : bmdFrameHasNoInputSource; }
    HRESULT GetBytes(void **buffer) override
    {
        *buffer = bytes_.data();
        return S_OK;
    }
    HRESULT GetTimecode(BMDTimecodeFormat, IDeckLinkTimecode **timecode) override
    {
        *timecode = nullptr;
        return S_FALSE;
    }
    HRESULT GetAncillaryData(IDeckLinkVideoFrameAncillary **ancillary) override
    {
        const std::string vanc = env("FAKE_DECKLINK_VANC", "all");
        *ancillary = nullptr;
        if (!c_->mode->lines || vanc == "none")
            return E_FAIL;
        if (atoi(env("FAKE_DECKLINK_VANC_10BIT_ONLY", "0")) && c_->format != bmdFormat10BitYUV)
            return E_FAIL;
        BMDPixelFormat reported = c_->format;
        if (vanc == "mismatch")
            reported = c_->format == bmdFormat10BitYUV ? bmdFormat8BitYUV : bmdFormat10BitYUV;
        *ancillary = new FakeAncillary(c_, reported, vanc);
        return S_OK;
    }
    HRESULT GetStreamTime(BMDTimeValue *frameTime, BMDTimeValue *frameDuration, BMDTimeScale timeScale) override
    {
        const ModeInfo *m = c_->mode;
        *frameDuration = (BMDTimeValue)((int64_t)timeScale * m->duration / m->scale);
        *frameTime = (BMDTimeValue)(index_ * (int64_t)timeScale * m->duration / m->scale);
        return S_OK;
    }
    HRESULT GetHardwareReferenceTimestamp(BMDTimeScale timeScale, BMDTimeValue *frameTime, BMDTimeValue *frameDuration) override
    {
        return GetStreamTime(frameTime, frameDuration, timeScale);
    }

private:
    std::shared_ptr<const Content> c_;
    bool signal_;
    int64_t index_;
    std::vector<uint8_t> bytes_;
};

class FakeAudio : public Com<IDeckLinkAudioInputPacket> {
public:
    FakeAudio(long frames, int bytes_per_frame, int64_t start, int64_t rate)
        : frames_(frames), start_(start), rate_(rate), data_((size_t)frames * bytes_per_frame, 0) {}
    long GetSampleFrameCount() override { return frames_; }
    HRESULT GetBytes(void **buffer) override
    {
        *buffer = data_.data();
        return S_OK;
    }
    HRESULT GetPacketTime(BMDTimeValue *packetTime, BMDTimeScale timeScale) override
    {
        *packetTime = (BMDTimeValue)(start_ * (int64_t)timeScale / rate_);
        return S_OK;
    }

private:
    long frames_;
    int64_t start_, rate_;
    std::vector<uint8_t> data_;
};

class FakeDisplayMode : public Com<IDeckLinkDisplayMode> {
public:
    explicit FakeDisplayMode(const ModeInfo *m) : m_(m) {}
    HRESULT GetName(const char **name) override
    {
        *name = strdup(m_->name);
        return S_OK;
    }
    BMDDisplayMode GetDisplayMode() override { return m_->mode; }
    long GetWidth() override { return m_->width; }
    long GetHeight() override { return m_->height; }
    HRESULT GetFrameRate(BMDTimeValue *frameDuration, BMDTimeScale *timeScale) override
    {
        *frameDuration = m_->duration;
        *timeScale = m_->scale;
        return S_OK;
    }
    BMDFieldDominance GetFieldDominance() override { return m_->field; }
    BMDDisplayModeFlags GetFlags() override { return m_->lines ? bmdDisplayModeColorspaceRec601 : bmdDisplayModeColorspaceRec709; }

private:
    const ModeInfo *m_;
};

class FakeModeIterator : public Com<IDeckLinkDisplayModeIterator> {
public:
    HRESULT Next(IDeckLinkDisplayMode **mode) override
    {
        if (i_ >= sizeof(kModes) / sizeof(kModes[0])) {
            *mode = nullptr;
            return S_FALSE;
        }
        *mode = new FakeDisplayMode(&kModes[i_++]);
        return S_OK;
    }

private:
    size_t i_ = 0;
};

class FakeInput : public Com<IDeckLinkInput_v14_2_1> {
public:
    ~FakeInput() override
    {
        stop();
        if (callback_)
            callback_->Release();
    }
    HRESULT DoesSupportVideoMode(BMDVideoConnection, BMDDisplayMode requestedMode, BMDPixelFormat requestedPixelFormat,
                                 BMDVideoInputConversionMode, BMDSupportedVideoModeFlags, BMDDisplayMode *actualMode,
                                 bool *supported) override
    {
        const bool ok = find_mode(requestedMode) && row_bytes_for(requestedPixelFormat, 720);
        if (actualMode)
            *actualMode = requestedMode;
        if (supported)
            *supported = ok;
        return S_OK;
    }
    HRESULT GetDisplayMode(BMDDisplayMode displayMode, IDeckLinkDisplayMode **result) override
    {
        const ModeInfo *m = find_mode(displayMode);
        *result = m ? new FakeDisplayMode(m) : nullptr;
        return m ? S_OK : E_INVALIDARG;
    }
    HRESULT GetDisplayModeIterator(IDeckLinkDisplayModeIterator **iterator) override
    {
        *iterator = new FakeModeIterator;
        return S_OK;
    }
    HRESULT SetScreenPreviewCallback(IDeckLinkScreenPreviewCallback_v14_2_1 *) override { return S_OK; }
    HRESULT EnableVideoInput(BMDDisplayMode displayMode, BMDPixelFormat pixelFormat, BMDVideoInputFlags) override
    {
        const ModeInfo *m = find_mode(displayMode);
        if (!m || !row_bytes_for(pixelFormat, m->width))
            return E_INVALIDARG;
        content_ = std::make_shared<const Content>(m, pixelFormat);
        return S_OK;
    }
    HRESULT DisableVideoInput() override
    {
        stop();
        content_.reset();
        return S_OK;
    }
    HRESULT GetAvailableVideoFrameCount(uint32_t *count) override
    {
        *count = 0;
        return S_OK;
    }
    HRESULT SetVideoInputFrameMemoryAllocator(IDeckLinkMemoryAllocator_v14_2_1 *) override { return S_OK; }
    HRESULT EnableAudioInput(BMDAudioSampleRate, BMDAudioSampleType sampleType, uint32_t channelCount) override
    {
        audio_bytes_ = (int)channelCount * (sampleType == bmdAudioSampleType32bitInteger ? 4 : 2);
        return S_OK;
    }
    HRESULT DisableAudioInput() override
    {
        audio_bytes_ = 0;
        return S_OK;
    }
    HRESULT GetAvailableAudioSampleFrameCount(uint32_t *count) override
    {
        *count = 0;
        return S_OK;
    }
    HRESULT StartStreams() override
    {
        if (!content_ || running_)
            return E_FAIL;
        running_ = true;
        thread_ = std::thread([this] { run(); });
        return S_OK;
    }
    HRESULT StopStreams() override
    {
        stop();
        return S_OK;
    }
    HRESULT PauseStreams() override
    {
        stop();
        return S_OK;
    }
    HRESULT FlushStreams() override { return S_OK; }
    HRESULT SetCallback(IDeckLinkInputCallback_v14_2_1 *cb) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cb)
            cb->AddRef();
        if (callback_)
            callback_->Release();
        callback_ = cb;
        return S_OK;
    }
    HRESULT GetHardwareReferenceClock(BMDTimeScale, BMDTimeValue *hardwareTime, BMDTimeValue *timeInFrame,
                                      BMDTimeValue *ticksPerFrame) override
    {
        *hardwareTime = 0;
        *timeInFrame = 0;
        *ticksPerFrame = 0;
        return S_OK;
    }

private:
    void stop()
    {
        running_ = false;
        if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
            thread_.join();
    }
    void run()
    {
        const std::shared_ptr<const Content> c = content_;
        const ModeInfo *m = c->mode;
        const bool signal = std::string(env("FAKE_DECKLINK_SIGNAL", "pal")) == (m->lines == 525 ? "ntsc" : "pal");
        const bool realtime = atoi(env("FAKE_DECKLINK_REALTIME", "0")) != 0;
        const int64_t signal_frames = atoll(env("FAKE_DECKLINK_SIGNAL_FRAMES", "-1"));
        auto next = std::chrono::steady_clock::now();
        int64_t samples = 0;
        for (int64_t i = 0; running_; i++) {
            /* 48 kHz: 1920 a frame at 25; 1601.6 at 29.97 (1602, 1601, ...) */
            const int64_t end = (i + 1) * 48000 * m->duration / m->scale;
            FakeFrame *frame = new FakeFrame(c, signal && (signal_frames < 0 || i < signal_frames), i);
            FakeAudio *audio = audio_bytes_ ? new FakeAudio((long)(end - samples), audio_bytes_, samples, 48000) : nullptr;
            samples = end;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (callback_)
                    callback_->VideoInputFrameArrived(frame, audio);
            }
            frame->Release();
            if (audio)
                audio->Release();
            if (realtime) {
                next += std::chrono::microseconds(1000000LL * m->duration / m->scale);
                std::this_thread::sleep_until(next);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
    }

    std::shared_ptr<const Content> content_;
    int audio_bytes_ = 0;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::mutex mutex_;
    IDeckLinkInputCallback_v14_2_1 *callback_ = nullptr;
};

class FakeAttributes : public Com<IDeckLinkProfileAttributes> {
public:
    HRESULT GetFlag(BMDDeckLinkAttributeID id, bool *value) override
    {
        switch (id) {
        case BMDDeckLinkVANCRequires10BitYUVVideoFrames:
            *value = atoi(env("FAKE_DECKLINK_VANC_10BIT_ONLY", "0")) != 0;
            return S_OK;
        case BMDDeckLinkSupportsInputFormatDetection:
            *value = false;
            return S_OK;
        default:
            *value = false;
            return E_NOTIMPL;
        }
    }
    HRESULT GetInt(BMDDeckLinkAttributeID id, int64_t *value) override
    {
        switch (id) {
        case BMDDeckLinkVideoInputConnections:
            *value = bmdVideoConnectionSDI | bmdVideoConnectionComponent | bmdVideoConnectionComposite | bmdVideoConnectionSVideo;
            return S_OK;
        case BMDDeckLinkAudioInputConnections:
            *value = bmdAudioConnectionEmbedded | bmdAudioConnectionAnalog;
            return S_OK;
        case BMDDeckLinkMaximumAudioChannels:
            *value = 16;
            return S_OK;
        case BMDDeckLinkVideoIOSupport:
            *value = bmdDeviceSupportsCapture;
            return S_OK;
        case BMDDeckLinkPersistentID:
        case BMDDeckLinkTopologicalID:
            *value = 0x0fa4e;
            return S_OK;
        default:
            *value = 0;
            return E_NOTIMPL;
        }
    }
    HRESULT GetFloat(BMDDeckLinkAttributeID, double *value) override
    {
        *value = 0;
        return E_NOTIMPL;
    }
    HRESULT GetString(BMDDeckLinkAttributeID id, const char **value) override
    {
        switch (id) {
        case BMDDeckLinkDisplayName: *value = strdup("Fake DeckLink"); return S_OK;
        case BMDDeckLinkModelName:   *value = strdup("Fake DeckLink"); return S_OK;
        case BMDDeckLinkDeviceHandle: *value = strdup("fake:0"); return S_OK;
        default: *value = nullptr; return E_NOTIMPL;
        }
    }
};

class FakeConfiguration : public Com<IDeckLinkConfiguration> {
public:
    HRESULT SetFlag(BMDDeckLinkConfigurationID, bool) override { return S_OK; }
    HRESULT GetFlag(BMDDeckLinkConfigurationID, bool *value) override
    {
        *value = false;
        return S_OK;
    }
    HRESULT SetInt(BMDDeckLinkConfigurationID, int64_t) override { return S_OK; }
    HRESULT GetInt(BMDDeckLinkConfigurationID, int64_t *value) override
    {
        *value = 0;
        return S_OK;
    }
    HRESULT SetFloat(BMDDeckLinkConfigurationID, double) override { return S_OK; }
    HRESULT GetFloat(BMDDeckLinkConfigurationID, double *value) override
    {
        *value = 0;
        return S_OK;
    }
    HRESULT SetString(BMDDeckLinkConfigurationID, const char *) override { return S_OK; }
    HRESULT GetString(BMDDeckLinkConfigurationID, const char **value) override
    {
        *value = strdup("");
        return S_OK;
    }
    HRESULT WriteConfigurationToPreferences() override { return S_OK; }
};

class FakeDeckLink : public Com<IDeckLink> {
public:
    HRESULT GetModelName(const char **name) override
    {
        *name = strdup("Fake DeckLink");
        return S_OK;
    }
    HRESULT GetDisplayName(const char **name) override
    {
        *name = strdup("Fake DeckLink");
        return S_OK;
    }
    HRESULT QueryInterface(REFIID iid, LPVOID *ppv) override
    {
        if (same_iid(iid, IID_IDeckLinkInput_v14_2_1)) {
            *ppv = static_cast<IDeckLinkInput_v14_2_1 *>(new FakeInput);
            return S_OK;
        }
        if (same_iid(iid, IID_IDeckLinkProfileAttributes)) {
            *ppv = static_cast<IDeckLinkProfileAttributes *>(new FakeAttributes);
            return S_OK;
        }
        if (same_iid(iid, IID_IDeckLinkConfiguration)) {
            *ppv = static_cast<IDeckLinkConfiguration *>(new FakeConfiguration);
            return S_OK;
        }
        return Com<IDeckLink>::QueryInterface(iid, ppv);
    }
};

class FakeIterator : public Com<IDeckLinkIterator> {
public:
    HRESULT Next(IDeckLink **deckLink) override
    {
        if (done_) {
            *deckLink = nullptr;
            return S_FALSE;
        }
        done_ = true;
        *deckLink = new FakeDeckLink;
        return S_OK;
    }

private:
    bool done_ = false;
};

class FakeApiInformation : public Com<IDeckLinkAPIInformation> {
public:
    HRESULT GetFlag(BMDDeckLinkAPIInformationID, bool *value) override
    {
        *value = false;
        return E_NOTIMPL;
    }
    HRESULT GetInt(BMDDeckLinkAPIInformationID id, int64_t *value) override
    {
        if (id != BMDDeckLinkAPIVersion)
            return E_NOTIMPL;
        *value = BLACKMAGIC_DECKLINK_API_VERSION;
        return S_OK;
    }
    HRESULT GetFloat(BMDDeckLinkAPIInformationID, double *value) override
    {
        *value = 0;
        return E_NOTIMPL;
    }
    HRESULT GetString(BMDDeckLinkAPIInformationID, const char **value) override
    {
        *value = strdup(BLACKMAGIC_DECKLINK_API_VERSION_STRING " (fake)");
        return S_OK;
    }
};

} // namespace

extern "C" {
__attribute__((visibility("default"))) IDeckLinkIterator *CreateDeckLinkIteratorInstance_0004(void) { return new FakeIterator; }
__attribute__((visibility("default"))) IDeckLinkAPIInformation *CreateDeckLinkAPIInformationInstance_0001(void) { return new FakeApiInformation; }
__attribute__((visibility("default"))) void *CreateVideoConversionInstance_0002(void) { return nullptr; }
__attribute__((visibility("default"))) void *CreateDeckLinkDiscoveryInstance_0003(void) { return nullptr; }
__attribute__((visibility("default"))) void *CreateVideoFrameAncillaryPacketsInstance_0002(void) { return nullptr; }
}
