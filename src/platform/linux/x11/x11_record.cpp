// x11_record.cpp - see x11_record.h.
#include "x11_record.h"
#include "../../paths.h"
#include "../../process_backend.h"

#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace hr {
namespace platform {

namespace {

// LC_ALL=C keeps the "Default Sink:" keys in English.
std::string Pactl(const char *args) {
    std::string out;
    FILE *p = popen((std::string("LC_ALL=C pactl ") + args + " 2>/dev/null").c_str(), "r");
    if (!p) return out;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), p)) out += buf;
    pclose(p);
    return out;
}

// Static ffmpeg builds often come without the pulse input; adding it would stop the whole recording.
bool FfmpegHasPulse(const std::string &ffmpeg) {
    auto proc = CreateChildProcess();
    SpawnSpec spec;
    spec.exe         = ffmpeg;
    spec.args        = {"-hide_banner", "-devices"};
    spec.pipe_stdout = true;
    if (!proc->Start(spec, nullptr)) return false;
    std::string out;
    char buf[1024];
    for (long n; (n = proc->ReadStdout(buf, sizeof(buf))) > 0;) out.append(buf, (size_t)n);
    proc->Wait(5000);
    std::istringstream lines(out);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream f(line);
        std::string flags, name;
        if (f >> flags >> name && name == "pulse" && flags.find('D') != std::string::npos) return true;
    }
    return false;
}

bool IsMonitor(const std::string &s) {
    return s.size() >= 8 && s.compare(s.size() - 8, 8, ".monitor") == 0;
}

}  // namespace

PulseSource FindPulseSource(const std::string &ffmpeg, const std::string &wanted_mic,
                            bool want_mic, bool want_desktop) {
    PulseSource r;
    if (!want_mic && !want_desktop) { r.note = "no sound: both sources are off"; return r; }
    if (!FfmpegHasPulse(ffmpeg)) { r.note = "no sound: this ffmpeg has no pulse input"; return r; }

    std::string sink, source;
    std::istringstream info(Pactl("info"));
    for (std::string line; std::getline(info, line);) {
        if (line.compare(0, 14, "Default Sink: ") == 0)   sink   = line.substr(14);
        if (line.compare(0, 16, "Default Source: ") == 0) source = line.substr(16);
    }
    bool have_wanted = false, have_default = false, have_monitor = false;
    std::istringstream list(Pactl("list short sources"));
    for (std::string line; std::getline(list, line);) {
        std::istringstream f(line);
        std::string index, name;
        if (!(f >> index >> name)) continue;
        if (name == wanted_mic) have_wanted = true;
        if (name == source) have_default = true;
        if (name == sink + ".monitor") have_monitor = true;
    }
    // A .hrc written on Windows holds a WASAPI id, and a monitor is not a microphone.
    std::string mic;
    if (want_mic) {
        if (have_wanted && !IsMonitor(wanted_mic)) mic = wanted_mic;
        else if (have_default && !IsMonitor(source)) mic = source;
    }
    // One source only: mixing two inside ffmpeg 6.1 delayed the sound and the screen capture lost seconds.
    if (want_desktop && have_monitor) {
        r.name = sink + ".monitor";
        r.note = mic.empty() ? "desktop audio" : "desktop audio, mic not mixed in yet";
    } else if (!mic.empty()) {
        r.name = mic;
        r.note = "mic";
    } else {
        r.note = "no sound: pactl found no source (is pulseaudio-utils installed?)";
    }
    return r;
}

std::vector<std::string> BuildX11GrabArgs(const X11RecordOptions &o) {
    std::vector<std::string> a = {"-hide_banner", "-nostdin", "-loglevel", "info"};
    // Sound goes first: with x11grab first, sound ended up as much as 2 s away from the picture.
    // 20 ms fragments: with the server default the end of the sound is lost on stop.
    if (!o.audio.empty())
        a.insert(a.end(), {"-thread_queue_size", "1024", "-f", "pulse", "-fragment_size", "3840", "-i", o.audio});
    a.insert(a.end(), {"-f", "x11grab", "-framerate", std::to_string(o.fps),
                       "-draw_mouse", o.draw_cursor ? "1" : "0"});
    std::string input = o.display;
    if (o.region) {
        a.push_back("-video_size");
        a.push_back(std::to_string(o.w) + "x" + std::to_string(o.h));
        input += "+" + std::to_string(o.x) + "," + std::to_string(o.y);
    }
    a.push_back("-i");
    a.push_back(input);
    // Both inputs stamp packets with the system clock; keeping those stamps keeps them in step.
    if (!o.audio.empty())
        a.insert(a.end(), {"-map", "1:v", "-map", "0:a", "-copyts", "-avoid_negative_ts", "make_zero",
                           "-c:a", "aac", "-b:a", o.audio_bitrate, "-ar", std::to_string(o.audio_rate),
                           "-ac", std::to_string(o.audio_channels)});
    // yuv420p needs even dimensions; cut an odd last row / column instead of failing to start.
    const std::string vf = o.scale.empty() ? "crop=trunc(iw/2)*2:trunc(ih/2)*2" : "scale=" + o.scale;
    a.insert(a.end(), {"-vf", vf,
                       "-c:v", "libx264", "-preset", o.preset, "-crf", std::to_string(o.crf), "-pix_fmt", "yuv420p",
                       "-y", o.output});
    return a;
}

bool X11GrabAvailable(std::string *why_not) {
    const char *d = std::getenv("DISPLAY");
    if (!d || !*d) {
        if (why_not) *why_not = "$DISPLAY is not set (no X11 or XWayland display to grab)";
        return false;
    }
    if (FindFfmpeg().empty()) {
        if (why_not) *why_not = "ffmpeg not found (install ffmpeg or set HOMREC_FFMPEG)";
        return false;
    }
    return true;
}

}  // namespace platform
}  // namespace hr
