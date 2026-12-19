#include "assistant/dictation_policy.hpp"

#include <cassert>
#include <string>

int main() {
    using namespace openstation;

    auto prog = [](double elapsed, double since_text, double since_voice, bool has_text) {
        DictationProgress p;
        p.elapsed_sec = elapsed;
        p.since_text_change_sec = since_text;
        p.since_voice_sec = since_voice;
        p.has_text = has_text;
        return p;
    };

    // 1. Nothing said yet: keep listening, then give up after the wait (sooner if the room is quiet).
    assert(dictation_should_end(prog(2.0, 2.0, 2.0, false)) == DictationEnd::None);
    assert(dictation_should_end(prog(6.9, 6.9, 6.9, false)) == DictationEnd::None);
    assert(dictation_should_end(prog(7.0, 7.0, 7.0, false)) == DictationEnd::NoSpeech);
    // Someone is talking but no word decoded yet: allow a few extra seconds.
    assert(dictation_should_end(prog(8.0, 8.0, 0.2, false)) == DictationEnd::None);
    assert(dictation_should_end(prog(10.0, 10.0, 0.1, false)) == DictationEnd::NoSpeech);

    // 2. Words recognised: a short pause mid-sentence does not end the dictation...
    assert(dictation_should_end(prog(3.0, 0.8, 0.8, true)) == DictationEnd::None);
    assert(dictation_should_end(prog(3.0, 1.7, 1.7, true)) == DictationEnd::None);
    // ...stable text plus a quiet room does.
    assert(dictation_should_end(prog(4.0, 1.8, 1.1, true)) == DictationEnd::Silence);
    // Text stable but the user is still making sound (thinking aloud, long word): wait.
    assert(dictation_should_end(prog(4.0, 2.0, 0.3, true)) == DictationEnd::None);
    // TV in the background keeps the level up: long-stable text still ends.
    assert(dictation_should_end(prog(9.0, 4.0, 0.0, true)) == DictationEnd::Silence);

    // 3. Hard limit.
    assert(dictation_should_end(prog(29.9, 0.1, 0.0, true)) == DictationEnd::None);
    assert(dictation_should_end(prog(30.0, 0.1, 0.0, true)) == DictationEnd::MaxLength);
    assert(std::string(dictation_end_reason(DictationEnd::Silence)) == "silence");
    assert(std::string(dictation_end_reason(DictationEnd::NoSpeech)) == "no_speech");

    // 4. Level bar: silence at the noise floor is 0, loud speech saturates, monotonic in between.
    assert(dictation_level(100.0f, 100.0f) == 0.0f);
    assert(dictation_level(100000.0f, 100.0f) == 1.0f);
    const float a = dictation_level(400.0f, 100.0f);
    const float b = dictation_level(1600.0f, 100.0f);
    assert(a > 0.0f && b > a && b < 1.0f);
    assert(dictation_level(0.0f, 0.0f) == 0.0f);

    // Speech threshold follows the noise floor.
    assert(dictation_voice_frame(2000.0f, 100.0f));
    assert(!dictation_voice_frame(150.0f, 100.0f));

    // 5. Recogniser text cleanup.
    assert(dictation_clean_text("") == "");
    assert(dictation_clean_text("   ") == "");
    assert(dictation_clean_text(" привет  как   дела ") == "привет как дела");
    assert(dictation_clean_text("включи\tмузыку\n") == "включи музыку");

    // 6. Session ids from the keyboard.
    assert(dictation_session_id_ok("d1733_42"));
    assert(dictation_session_id_ok("a-B-9"));
    assert(!dictation_session_id_ok(""));
    assert(!dictation_session_id_ok("bad id"));
    assert(!dictation_session_id_ok("x\"y"));
    assert(!dictation_session_id_ok(std::string(49, 'a')));

    return 0;
}
