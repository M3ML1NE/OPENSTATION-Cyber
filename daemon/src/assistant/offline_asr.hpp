#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {
class OfflineAsrStream;

// Local Russian speech recognition; never sends microphone samples to a server.
class OfflineAsr {
public:
    OfflineAsr();
    ~OfflineAsr();
    OfflineAsr(const OfflineAsr&) = delete;
    OfflineAsr& operator=(const OfflineAsr&) = delete;

    // One process-wide recogniser: quick commands and keyboard dictation share the loaded model.
    static OfflineAsr& shared();

    bool initialize(std::string& error);
    bool is_ready() const { return ready_.load(std::memory_order_acquire); }
    bool recognize(const std::vector<int16_t>& pcm, std::string& text, std::string& error);

    // Live recognition: feed audio as it arrives and read the running transcript.
    std::unique_ptr<OfflineAsrStream> open_stream(std::string& error);

private:
    friend class OfflineAsrStream;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::mutex mutex_;
    // Lock-free readiness: loading the model holds mutex_ for ~20 s, status checks must not wait.
    std::atomic<bool> ready_{false};
};

class OfflineAsrStream {
public:
    ~OfflineAsrStream();
    OfflineAsrStream(const OfflineAsrStream&) = delete;
    OfflineAsrStream& operator=(const OfflineAsrStream&) = delete;

    void accept(const int16_t* pcm, size_t count);  // 16 kHz mono
    std::string text();                             // current hypothesis
    std::string finish();                           // flush the tail and return the final text

private:
    friend class OfflineAsr;
    OfflineAsrStream(OfflineAsr& owner, const void* stream) : owner_(owner), stream_(stream) {}
    OfflineAsr& owner_;
    const void* stream_ = nullptr;
    bool finished_ = false;
    std::vector<float> scratch_;
};
}
