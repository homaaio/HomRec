// audio_internal.h - private to audio.cpp and audio_extra.cpp (the audio code is split across those files).
// Not for use by other code. Moved unchanged from the top of audio.cpp (WAV helpers, WasapiStream, device lookup);
// the only edit is `inline` in place of `static` on the free functions, so every including .cpp can have them.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <endpointvolume.h>

#include <atomic>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cassert>
#include <exception>
#include <memory>

#include "../utils/log.h"
#include "pcm_ring.h"
#include "wav_util.h"
#include "audio_mixer.h"   // live mixer + resampler (portable, unit-tested)

#ifdef _WIN32
  #define HR_EXPORT extern "C" __declspec(dllexport)
#else
  #define HR_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// ---------------------------------------------------------------------------
// WAV helpers
// ---------------------------------------------------------------------------

#pragma pack(push, 1)
struct WavHeader {
    char     riff[4]       = {'R','I','F','F'};
    uint32_t chunk_size    = 0;
    char     wave[4]       = {'W','A','V','E'};
    char     fmt[4]        = {'f','m','t',' '};
    uint32_t subchunk1     = 16;
    uint16_t audio_fmt     = 1;  // PCM
    uint16_t num_channels  = 2;
    uint32_t sample_rate   = 44100;
    uint32_t byte_rate     = 0;
    uint16_t block_align   = 0;
    uint16_t bits_per_smp  = 16;
    char     data[4]       = {'d','a','t','a'};
    uint32_t data_size     = 0;
};
#pragma pack(pop)

inline bool wav_write(const char* path,
                      const std::vector<int16_t>& pcm,
                      uint16_t channels,
                      uint32_t rate = 44100)
{
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    WavHeader h;
    h.num_channels = channels;
    h.sample_rate  = rate;
    h.bits_per_smp = 16;
    h.block_align  = channels * 2;
    h.byte_rate    = rate * channels * 2;
    uint32_t data_bytes = (uint32_t)(pcm.size() * 2);
    h.data_size    = data_bytes;
    h.chunk_size   = 36 + data_bytes;
    fwrite(&h, sizeof(h), 1, f);
    fwrite(pcm.data(), 2, pcm.size(), f);
    fclose(f);
    return true;
}

// Incremental WAV streaming
inline FILE* wav_stream_open(const char* path)
{
    if (!path || !path[0]) return nullptr;
    FILE* f = fopen(path, "wb");
    if (!f) return nullptr;
    WavHeader h; // placeholder - real channel/rate/size patched in on close
    if (fwrite(&h, sizeof(h), 1, f) != 1) { fclose(f); return nullptr; }
    return f;
}

inline void wav_stream_append(FILE* f, const int16_t* data, size_t n)
{
    if (!f || !data || n == 0) return;
    fwrite(data, 2, n, f);
}

// Seeks back to patch the header now that the real channel count/rate/byte count are
// known, then closes the file.
inline void wav_stream_close(FILE* f, uint16_t channels, uint32_t rate, uint64_t data_bytes)
{
    if (!f) return;
    WavHeader h;
    h.num_channels = channels;
    h.sample_rate  = rate;
    h.bits_per_smp = 16;
    h.block_align  = (uint16_t)(channels * 2);
    h.byte_rate    = rate * channels * 2;
    // Above 4 GiB (~6.2 h of 48 kHz stereo) the 32-bit size fields can't hold the length: they used to
    // wrap around silently. 0xFFFFFFFF = "until end of file" (ffmpeg reads that fine); HomRec's own
    // readers take the length from the file size (hrwav::EffectiveDataBytes).
    uint32_t riff_sz = 0, data_sz = 0;   // locals: can't bind a reference to a packed field
    hrwav::SizeFields(data_bytes, riff_sz, data_sz);
    h.chunk_size = riff_sz;
    h.data_size  = data_sz;
    fseek(f, 0, SEEK_SET);
    fwrite(&h, sizeof(h), 1, f);
    fclose(f);
}

inline bool wav_read(const char* path,
                     std::vector<int16_t>& pcm,
                     uint16_t& channels,
                     uint32_t& rate)
{
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    WavHeader h;
    if (fread(&h, sizeof(h), 1, f) != 1) { fclose(f); return false; }
    channels = h.num_channels;
    rate     = h.sample_rate;
    // Whole-file read: only sane for short files. Refuse anything that wouldn't fit comfortably in RAM
    // instead of allocating gigabytes (or, for a bad header, reading nothing and reporting success).
    uint64_t fsz = 0;
    if (!hrwav::FileSize64(f, fsz) || fsz < sizeof(h)) { fclose(f); return false; }
    const uint64_t bytes = hrwav::EffectiveDataBytes(h.data_size, fsz - sizeof(h));
    if (bytes == 0 || bytes > (1ull << 30)) { fclose(f); return false; }
    size_t n = (size_t)(bytes / 2);
    pcm.resize(n);
    n = fread(pcm.data(), 2, n, f);
    pcm.resize(n);
    fclose(f);
    return true;
}
inline void resample_linear_stereo(std::vector<int16_t>& buf,
                                    uint32_t from_rate, uint32_t to_rate)
{
    if (from_rate == 0 || to_rate == 0 || from_rate == to_rate || buf.empty())
        return;

    const size_t frames_in = buf.size() / 2; // stereo
    const double ratio = (double)to_rate / (double)from_rate;
    const size_t frames_out = (size_t)((double)frames_in * ratio);
    if (frames_out == 0) { buf.clear(); return; }

    std::vector<int16_t> out(frames_out * 2);
    for (size_t i = 0; i < frames_out; ++i) {
        double src_pos = (double)i / ratio;
        size_t i0 = (size_t)src_pos;
        size_t i1 = std::min(i0 + 1, frames_in - 1);
        double frac = src_pos - (double)i0;

        for (int ch = 0; ch < 2; ++ch) {
            double s0 = buf[i0 * 2 + ch];
            double s1 = buf[i1 * 2 + ch];
            double v = s0 + (s1 - s0) * frac;
            if (v > 32767.0) v = 32767.0;
            if (v < -32768.0) v = -32768.0;
            out[i * 2 + ch] = (int16_t)v;
        }
    }
    buf = std::move(out);
}

// ---------------------------------------------------------------------------
// RMS level 0-100
// ---------------------------------------------------------------------------
inline int calc_rms(const int16_t* buf, size_t n)
{
    if (!n) return 0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i)
        sum += (double)buf[i] * buf[i];
    double rms = std::sqrt(sum / n);
    if (rms < 1.0) return 0;  // true digital silence

    // A raw *linear* divide such as `min(100, (int)(rms / 150.0))` would require an RMS of
    // ~15000 (already quite loud -- roughly half of full scale, 32768) just to reach 100 on
    // the meter, and anything under ~150 would round straight down to 0.
    double dbfs = 20.0 * std::log10(rms / 32768.0);
    const double floor_db = -50.0;
    double pct = (dbfs - floor_db) / (0.0 - floor_db) * 100.0;
    if (pct < 0.0)   pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    return (int)(pct + 0.5);
}

// ---------------------------------------------------------------------------
// WASAPI stream wrapper
// ---------------------------------------------------------------------------
struct WasapiStream {
    IMMDeviceEnumerator*  enumerator  = nullptr;
    IMMDevice*            device      = nullptr;
    IAudioClient*         client      = nullptr;
    IAudioCaptureClient*  capture     = nullptr;
    WAVEFORMATEX*         mix_fmt     = nullptr;
    bool                  loopback    = false;
    uint16_t              channels    = 2;
    uint32_t              rate        = 44100;
    HANDLE                data_event  = nullptr;

    // Wall-clock bookkeeping for loopback gap filling (see read()).
    bool                  clock_started = false;
    LARGE_INTEGER         clock_t0{};
    LARGE_INTEGER         clock_freq{};
    int64_t               frames_total = 0;   // stereo frames delivered (incl. padding) since clock_t0

    // Per-recording diagnostics (reset by reset_stats(), reported by log_stats()): how much silence
    // was inserted to keep this stream on the wall clock, how much surplus was dropped, how many
    // times WASAPI itself said "samples were lost" (AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY).
    int64_t               stat_padded_frames  = 0;
    int64_t               stat_trimmed_frames = 0;
    int                   stat_pad_events     = 0;
    int                   stat_trim_events    = 0;
    int                   stat_discontinuities = 0;
    void reset_stats() {
        stat_padded_frames = stat_trimmed_frames = 0;
        stat_pad_events = stat_trim_events = stat_discontinuities = 0;
    }
    void log_stats(const char *who) const {
        if (!stat_pad_events && !stat_trim_events && !stat_discontinuities) return;
        const double r = rate > 0 ? (double)rate : 48000.0;
        hr::log::info(std::string("Audio sync (") + who + "): kept on the wall clock - " +
                    std::to_string(stat_pad_events) + " gap(s) filled with " +
                    std::to_string((long long)(stat_padded_frames * 1000.0 / r)) + " ms of silence, " +
                    std::to_string(stat_trim_events) + " surplus trim(s) of " +
                    std::to_string((long long)(stat_trimmed_frames * 1000.0 / r)) + " ms, " +
                    std::to_string(stat_discontinuities) + " WASAPI discontinuity flag(s).");
    }

    // 2.4: per-process loopback (a browser / one window's sound) - defined in audio_extra.cpp
    bool open_process(unsigned long pid);

    bool open(bool is_loopback, IMMDevice* dev)
    {
        loopback = is_loopback;
        device   = dev;
        device->AddRef();

        // (handle/COM leak on any Start() that fails partway):
        HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL,
                                      nullptr, (void**)&client);
        if (FAILED(hr)) { close(); return false; }

        hr = client->GetMixFormat(&mix_fmt);
        if (FAILED(hr)) { close(); return false; }

        channels = (uint16_t)mix_fmt->nChannels;
        rate     = mix_fmt->nSamplesPerSec;

        AUDCLNT_SHAREMODE mode = AUDCLNT_SHAREMODE_SHARED;
        DWORD flags = (is_loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0)
                      | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        // 2 s of buffer (units of 100 ns). The value used to be 2000000 = only 200 ms: any stall of the
        // capture thread longer than that (CPU at 100%, a game hogging the cores) made WASAPI overwrite
        // unread samples, and the recording silently lost that audio -> A/V drift.
        hr = client->Initialize(mode, flags,
                                20000000LL, 0, mix_fmt, nullptr);
        if (FAILED(hr)) { close(); return false; }

        data_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!data_event) { close(); return false; }
        hr = client->SetEventHandle(data_event);
        if (FAILED(hr)) { close(); return false; }

        hr = client->GetService(__uuidof(IAudioCaptureClient),
                                (void**)&capture);
        if (FAILED(hr)) { close(); return false; }

        hr = client->Start();
        if (FAILED(hr)) { close(); return false; }
        QueryPerformanceFrequency(&clock_freq);
        QueryPerformanceCounter(&clock_t0);
        frames_total  = 0;
        clock_started = true;
        return true;
    }

    // Used while recording is paused: throw away whatever WASAPI queued up
    // (up to its 2s buffer) so it isn't appended after resume, and restart
    // the wall-clock baseline so the paused time isn't padded as silence.
    void drain_and_rebase()
    {
        if (capture) {
            UINT32 pkt = 0;
            while (SUCCEEDED(capture->GetNextPacketSize(&pkt)) && pkt > 0) {
                BYTE* d = nullptr; UINT32 n = 0; DWORD f = 0;
                if (FAILED(capture->GetBuffer(&d, &n, &f, nullptr, nullptr))) break;
                capture->ReleaseBuffer(n);
            }
        }
        clock_started = false;
    }

    // Read available frames, convert to int16 stereo 44100
    // Returns number of int16 samples written to out (interleaved)
    int read(std::vector<int16_t>& out)
    {
        if (!capture) return 0;
        int total = 0;
        UINT32 pkt = 0;
        const size_t start_idx = out.size();
        while (SUCCEEDED(capture->GetNextPacketSize(&pkt)) && pkt > 0) {
            BYTE* data = nullptr;
            UINT32 n   = 0;
            DWORD  flags = 0;
            if (FAILED(capture->GetBuffer(&data, &n, &flags, nullptr, nullptr)))
                break;

            bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++stat_discontinuities;

            // mix_fmt is always float (WAVE_FORMAT_IEEE_FLOAT) in WASAPI shared
            // Convert float → int16, down/up-mix channels, resample if needed
            bool is_float = (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                             (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                              mix_fmt->cbSize >= 22));

            size_t prev = out.size();
            out.resize(prev + n * 2); // 2 = target stereo
            int16_t* dst = out.data() + prev;

            if (silent) {
                memset(dst, 0, n * 2 * sizeof(int16_t));
            } else if (is_float) {
                const float* src = (const float*)data;
                uint32_t src_ch  = mix_fmt->nChannels;
                for (UINT32 i = 0; i < n; ++i) {
                    float l = src[i * src_ch];
                    float r = (src_ch > 1) ? src[i * src_ch + 1] : l;
                    dst[i*2]   = (int16_t)(std::max(-1.0f, std::min(1.0f, l)) * 32767.f);
                    dst[i*2+1] = (int16_t)(std::max(-1.0f, std::min(1.0f, r)) * 32767.f);
                }
            } else {
                // int16 input
                const int16_t* src = (const int16_t*)data;
                uint32_t src_ch    = mix_fmt->nChannels;
                for (UINT32 i = 0; i < n; ++i) {
                    dst[i*2]   = src[i * src_ch];
                    dst[i*2+1] = (src_ch > 1) ? src[i * src_ch + 1] : src[i * src_ch];
                }
            }
            total += (int)(n * 2);
            capture->ReleaseBuffer(n);
        }

        // A/V SYNC FIX (system audio "runs ahead" of the video): WASAPI loopback delivers NO
        // packets at all while nothing is playing - the silence is simply absent, not sent as
        // zeros.
        // A/V SYNC FIX 2: the same wall-clock bookkeeping now runs for EVERY stream, not only for the
        // system-audio loopback. A microphone has no "no packets while silent" case, but its samples are
        // lost when the capture thread is starved or WASAPI overruns, and it used to get no correction
        // at all: the mic track came out shorter than the video, so everything after the first stall
        // sat early or late against the picture. Zeros are inserted where samples are missing, and
        // surplus samples (a device clock running fast) are dropped, so the audio length keeps
        // matching the video length - which is paced by the same QueryPerformanceCounter.
        if (rate > 0 && clock_freq.QuadPart > 0) {   // no clock -> no correction (never trim blindly)
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            if (!clock_started) {
                clock_t0 = now;
                frames_total = 0;
                clock_started = true;
            }
            const int64_t frames_new = (int64_t)(out.size() - start_idx) / 2;
            const double elapsed_frames = clock_freq.QuadPart > 0
                ? (double)(now.QuadPart - clock_t0.QuadPart) * (double)rate / (double)clock_freq.QuadPart
                : 0.0;
            const int64_t deficit = (int64_t)elapsed_frames - (frames_total + frames_new);
            int64_t new_kept = frames_new;
            if (deficit > (int64_t)rate / 20) {
                out.insert(out.begin() + (ptrdiff_t)start_idx, (size_t)deficit * 2, (int16_t)0);
                frames_total += deficit;
                total += (int)(deficit * 2);
                stat_padded_frames += deficit;
                ++stat_pad_events;
            } else if (-deficit > (int64_t)rate / 4 && frames_new > 0) {
                // More audio than wall-clock time (fast device clock): drop the surplus from the end of
                // this read, keeping ~20 ms of headroom so it doesn't trim again on the very next read.
                int64_t trim = -deficit - (int64_t)rate / 50;
                if (trim > frames_new) trim = frames_new;
                if (trim > 0) {
                    out.resize(out.size() - (size_t)trim * 2);
                    total -= (int)(trim * 2);
                    new_kept -= trim;
                    stat_trimmed_frames += trim;
                    ++stat_trim_events;
                }
            }
            frames_total += new_kept;
        }
        return total;
    }

    void close()
    {
        if (client)   { client->Stop(); }
        if (capture)  { capture->Release();  capture  = nullptr; }
        if (client)   { client->Release();   client   = nullptr; }
        if (device)   { device->Release();   device   = nullptr; }
        if (mix_fmt)  { CoTaskMemFree(mix_fmt); mix_fmt = nullptr; }
        if (enumerator) { enumerator->Release(); enumerator = nullptr; }
        if (data_event) { CloseHandle(data_event); data_event = nullptr; }
    }
};

// ---------------------------------------------------------------------------
// Device helpers
// ---------------------------------------------------------------------------
inline IMMDeviceEnumerator* make_enumerator()
{
    IMMDeviceEnumerator* e = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                     CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&e);
    return e;
}

inline IMMDevice* get_default_output(IMMDeviceEnumerator* e)
{
    IMMDevice* dev = nullptr;
    e->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    return dev;
}

inline IMMDevice* find_input_by_id(IMMDeviceEnumerator* e, const wchar_t* id)
{
    if (!id || !*id) return nullptr;
    IMMDevice* dev = nullptr;
    e->GetDevice(id, &dev);
    return dev;
}

inline IMMDevice* get_default_input(IMMDeviceEnumerator* e)
{
    IMMDevice* dev = nullptr;
    e->GetDefaultAudioEndpoint(eCapture, eConsole, &dev);
    return dev;
}

// Find first input device whose name contains any of the keywords
inline IMMDevice* find_input_by_name(IMMDeviceEnumerator* e,
                                     const wchar_t* const* kws, int nkw)
{
    IMMDeviceCollection* col = nullptr;
    if (FAILED(e->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)))
        return nullptr;
    UINT cnt = 0; col->GetCount(&cnt);
    for (UINT i = 0; i < cnt; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev))) continue;
        IPropertyStore* ps = nullptr;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT pv; PropVariantInit(&pv);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) &&
                pv.vt == VT_LPWSTR)
            {
                std::wstring nm(pv.pwszVal);
                std::wstring nl = nm;
                for (auto& c : nl) c = towlower(c);
                for (int k = 0; k < nkw; ++k) {
                    if (nl.find(kws[k]) != std::wstring::npos) {
                        PropVariantClear(&pv);
                        ps->Release();
                        col->Release();
                        return dev;
                    }
                }
            }
            PropVariantClear(&pv);
            ps->Release();
        }
        dev->Release();
    }
    col->Release();
    return nullptr;
}
