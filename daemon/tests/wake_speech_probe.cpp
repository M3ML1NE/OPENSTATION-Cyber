// Replays synthetic mono 16 kHz s16le fixtures using the installed models.
// No microphone, speaker, network, assistant session, or device configuration.
#include "assistant/wake_word.hpp"
#include "assistant/wake_interrupt_policy.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>
#include <vector>

using namespace openstation;
using namespace std::chrono_literals;

int main(int argc, char** argv) {
    if (argc != 2 && argc != 4) return 2;
    std::ifstream manifest(argv[1]);
    std::string id;
    float noise;
    int rows = 0;
    std::string hits;
    WakeWordSettings cfg;
    cfg.stop_keywords = with_voice_stop_keywords("",cfg.mic_sensitivity);
    if (argc==4) { cfg.threshold=std::stof(argv[2]); cfg.score=std::stof(argv[3]); }
    std::mutex hits_lock;
    WakeWordEngine engine;
    engine.start(cfg,[&](const std::string& kw, uint64_t){ std::lock_guard<std::mutex> l(hits_lock); hits+=kw+","; });
    auto deadline=std::chrono::steady_clock::now()+80s;
    while (!engine.is_ready()) {
        if (std::chrono::steady_clock::now()>deadline) return 6;
        std::this_thread::sleep_for(4ms);
    }
    while (manifest >> id >> noise) {
        if (id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) return 3;
        std::ifstream input(id + ".pcm", std::ios::binary | std::ios::ate);
        const auto bytes = static_cast<std::streamoff>(input.tellg());
        if (bytes <= 0 || bytes % 2 || bytes > 320000) return 4;
        std::vector<int16_t> pcm(((bytes/2 + 511)/512)*512);
        input.seekg(0);
        if (!input.read(reinterpret_cast<char*>(pcm.data()),bytes)) return 5;
        deadline=std::chrono::steady_clock::now()+25s;
        engine.set_paused(true);
        engine.set_paused(false);
        { std::lock_guard<std::mutex> l(hits_lock); hits.clear(); }
        // Only one batch queued at a time. An invalid recovery request is
        // serviced on the same worker after the last batch, with no decode.
        for (size_t i=0;i<pcm.size();i+=8192) {
            size_t n=std::min<size_t>(8192,pcm.size()-i);
            engine.feed_audio_16k(pcm.data()+i,n,noise,false,i+n);
            while (engine.get_status_json().get("queuedAudioMs")->as_i64()>0) {
                if (std::chrono::steady_clock::now()>deadline) return 7;
                std::this_thread::sleep_for(2ms);
            }
        }
        engine.confirm_recovery({0},"__invalid__");
        auto state=engine.get_status_json();

        if (state.get("queueOverflows")->as_i64()!=0) return 8;
        std::unique_lock<std::mutex> lock(hits_lock);
        std::printf("ROW\t%s\t%s\t%s\n",id.c_str(),hits.empty()?"-":hits.c_str(),state.dump(-1).c_str());
        std::fflush(stdout);
        ++rows;
        bool cooldown = !hits.empty();
        lock.unlock();
        if (cooldown) std::this_thread::sleep_for(1505ms);
    }
    engine.stop();
    std::printf("DONE %d\n",rows);
    return rows ? 0 : 9;
}
