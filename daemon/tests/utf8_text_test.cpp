// UTF-8 helpers used on everything that reaches Gemini Live (text frames must be valid UTF-8).
#include "utils/text.hpp"

#include <cassert>
#include <cstdio>
#include <string>

int main() {
    using namespace openstation;

    // Lower-case over the whole Russian alphabet (Р..Я live in the D1 block), ё -> е.
    assert(ascii_and_ru_lower("АБВ РСТ ЯЁ abc XYZ") == "абв рст яе abc xyz");

    // Prefix/suffix never split a character.
    const std::string ru = "привет";  // 12 bytes
    assert(utf8_prefix(ru, 12) == ru);
    assert(utf8_prefix(ru, 5) == "пр");
    assert(utf8_prefix("a" + ru, 4) == "aп");
    assert(utf8_prefix(ru, 0).empty());
    assert(utf8_suffix(ru, 5) == "ет");
    assert(utf8_suffix(ru, 100) == ru);
    for (size_t n = 0; n <= ru.size() + 1; ++n) {
        assert(utf8_is_valid(utf8_prefix("x" + ru + "\xF0\x9F\x99\x82", n)));
        assert(utf8_is_valid(utf8_suffix("x" + ru + "\xF0\x9F\x99\x82", n)));
    }

    // Validation: good text, emoji, and the classic broken cases.
    assert(utf8_is_valid("ok ✓ 🙂 ёж"));
    assert(!utf8_is_valid(std::string("\xD0", 1)));              // cut in the middle of "р"
    assert(!utf8_is_valid("\xC0\xAF"));                          // overlong
    assert(!utf8_is_valid("\xED\xA0\x80"));                      // surrogate
    assert(!utf8_is_valid("\xF4\x90\x80\x80"));                  // above U+10FFFF
    assert(!utf8_is_valid("\x80"));                              // stray continuation

    // Sanitize keeps valid text and replaces only the bad bytes.
    assert(utf8_sanitize("ёж") == "ёж");
    assert(utf8_sanitize(std::string("пр\xD0", 5)) == "пр\xEF\xBF\xBD");
    assert(utf8_is_valid(utf8_sanitize("\xC0\xAF a \xED\xA0\x80 b \xFF")));

    std::printf("ALL_UTF8_TEXT_TESTS_PASSED\n");
    return 0;
}
