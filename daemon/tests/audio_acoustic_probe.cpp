// Explicit, local ARM diagnostic. Plays a short speech fixture through the
// normal audio path. No microphone audio is saved, printed or transmitted.
#include "hw/audio_engine.hpp"
#include "assistant/live_turn_policy.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>

namespace openstation {
namespace {
constexpr int hz = 16000, chunk = 320;
constexpr int seconds = 7;

struct Stats {
    double input = 0, ns = 0, previous = 0, full = 0, agc = 0;
    int frames = 0, aligned = 0, ref = 0, delay = 0, clips = 0;
    void print(const char* label) const {
        if (!frames) return;
        auto rms = [&](double energy){ return std::sqrt(energy / (frames * chunk)); };
        std::printf("%s frames=%d mic=%.1f nsOnly=%.1f r2=%.1f full=%.1f delivered=%.1f "
                    "combined=%.2fdB vsR2=%.2fdB ref=%d aligned=%d delay=%d clips=%d\n",
                    label,frames,rms(input),rms(ns),rms(previous),rms(full),rms(agc),
                    10*std::log10(std::max(input,1.)/std::max(full,1.)),
                    10*std::log10(std::max(previous,1.)/std::max(full,1.)),ref,aligned,
                    aligned ? delay/aligned : 0,clips);
    }
};
}

struct AudioCaptureFixture {
    AudioEngine engine;
    WebRtcApmFilter noise, r2;
    std::mutex gate_lock;
    EchoTracker echo;
    BargeInGate gate;
    Stats idle, playing, bins[seconds+2];
    int triggers = 0, ticks = -1;
    std::atomic<int> frames{0};
    std::atomic<bool> bad{false};
    void receive(const int16_t* out, size_t n, float rms, bool vqe, float raw, float floor) {
        if (!vqe || n != chunk || engine.clean_buf_.size()!=chunk ||
            engine.raw_batch_buf_.size()!=chunk || engine.active_channels_.load()!=1 ||
            engine.active_sample_rate_.load()!=hz) { bad.store(true); return; }
        float x[chunk];
        std::copy_n(engine.clean_buf_.data(), chunk, x);
        noise.process(x,nullptr,chunk,0);
        // Same input, reference, frame boundaries and delay for both branches.
        if (engine.ref16_batch_buf_.size()!=chunk) { bad.store(true); return; }
        float prev[chunk];
        std::copy_n(engine.clean_buf_.data(), chunk, prev);
        r2.process(prev,engine.ref16_batch_buf_.data(),chunk,
                   engine.render_alignment_.shift_ms() ? RenderAlignment::headroom_ms : 60);
        const bool ref = engine.webrtc_apm_.reference_active();
        if (ticks < 0 && ref) ticks = 0;
        const bool aligned = engine.echo_reference_aligned();
        auto count = [&](Stats& s) {
            ++s.frames;
            s.ref += ref;
            s.aligned += aligned;
            if (aligned) s.delay += engine.aec_delay_ms_.load();
            for (int i=0; i<chunk; ++i) {
                const double mic=engine.clean_buf_[i], clean=engine.raw_batch_buf_[i];
                s.input += mic*mic;
                s.ns += x[i]*x[i];
                s.previous += prev[i]*prev[i];
                s.full += clean*clean;
                s.agc += double(out[i])*out[i];
                s.clips += std::abs(int(out[i]))>=32760;
            }
        };
        if (ticks>=0) {
            if (ticks<seconds*50) count(playing);
            if (ticks<(seconds+2)*50) count(bins[ticks/50]);
            std::lock_guard<std::mutex> lk(gate_lock);
            bool explained=echo.observe(raw,floor,aligned,vqe);
            if (gate.feed(rms,floor,ref,true,true,true,explained,raw,floor)==
                BargeInGate::Result::TriggerBargeIn) ++triggers;
            ++ticks;
        } else if (frames.load()>=20) count(idle);
        ++frames;
    }
    int run(std::vector<int16_t>& speech) {
        using namespace std::chrono_literals;
        noise.configure(false,true,2,true);
        r2.configure(true,true,2,true);
        engine.set_playback_reference_sink([&](const int16_t* p,size_t n){
            std::lock_guard<std::mutex> lk(gate_lock);
            echo.feed_reference(p,n);
        });
        if (!engine.start(AudioConfig{},[&](auto... args){receive(args...);},{})) return 2;
        for (int i=0;i<200 && frames.load()<75 && !bad.load();++i) std::this_thread::sleep_for(20ms);
        if (frames.load()<75 || bad.load()) {engine.stop(); return 3;}
        engine.play_pcm(speech.data(),speech.size(),hz,1);
        std::this_thread::sleep_for(8100ms);
        engine.stop();
        idle.print("ambient");
        for (int i=0;i<seconds+2;++i) {
            char label[32]; std::snprintf(label,sizeof(label),"second-%d",i+1);
            bins[i].print(label);
        }
        playing.print("playback");
        std::printf("barge=%d errors=%u\n",triggers,unsigned(r2.errors()+noise.errors()+engine.apm_errors_.load()));
        return bad.load() || playing.frames<seconds*50 || r2.errors() || noise.errors() || engine.apm_errors_.load() ? 4 : 0;
    }
};
}

int main(int argc, char** argv) {
    using namespace openstation;
    if (argc!=3 || std::string(argv[1])!="--play-and-measure") {
        std::fprintf(stderr,"Usage: audio_acoustic_probe --play-and-measure far.pcm (mono 16 kHz s16)\n");
        return 1;
    }
    std::vector<int16_t> speech(seconds*hz);
    std::ifstream input(argv[2],std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(speech.data()),speech.size()*sizeof(int16_t))) return 1;
    for (int i=0;i<int(speech.size());++i) {
        const double ramp=std::min({1.,i/320.,(speech.size()-1-i)/320.});
        speech[i]=static_cast<int16_t>(std::clamp(speech[i]*0.72*ramp,-9000.,9000.));
    }
    AudioCaptureFixture probe;
    return probe.run(speech);
}
