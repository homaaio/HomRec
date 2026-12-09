// audio_extra.h - private to audio.cpp and audio_extra.cpp: the extra Audio Mixer channels (audio_extra.cpp)
// as the live mixer in audio.cpp reads them. Not for use by other code.
// Moved unchanged from the old audio_extra.inc; `inline` in place of `static`, and the three declarations at the end.
#pragma once

#include "audio_internal.h"

namespace hrx {

struct Extra {
    int                 id   = 0;
    int                 kind = 0;
    std::wstring        target;
    unsigned long       pid  = 0;

    std::atomic<float>  vol{1.0f};
    std::atomic<bool>   mute{false};
    std::atomic<int>    level{0};
    std::atomic<bool>   ok{false};
    std::atomic<bool>   run{false};
    std::atomic<bool>   buffering{false};
    float               smooth = 1.0f;      // worker-thread only

    // kinds 0/1
    WasapiStream        stream;
    std::thread         th;
    PcmRing             buf;            // lock: mu (see pcm_ring.h)
    std::vector<int16_t> scratch;       // flush staging, reused (lock: g_extras_mu)
    std::mutex          mu;
    FILE               *out_file = nullptr;
    uint64_t            out_bytes = 0;

    // kind 2
    std::wstring        wav_path;
    FILE               *rf = nullptr;
    long                data_off = 0;
    uint32_t            data_bytes = 0;
    uint32_t            file_rate = 44100;
};

inline std::vector<std::unique_ptr<Extra>> g_extras;
inline std::mutex                          g_extras_mu;
inline std::atomic<bool>                   g_extra_recording{false};

inline Extra *find_extra_locked(int id)
{
    for (auto &p : g_extras) if (p->id == id) return p.get();
    return nullptr;
}

} // namespace hrx

// Defined in audio_extra.cpp, called from audio.cpp.
void extra_on_pause(bool paused);
void extra_flush();
HR_EXPORT void hr_audio_extra_end_live();
