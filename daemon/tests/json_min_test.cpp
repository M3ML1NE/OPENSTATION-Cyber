#include "utils/json_min.hpp"

#include <cassert>
#include <cstdint>
#include <string>

using openstation::json::Parser;
using openstation::json::Value;

static Value parse(const std::string& s) {
    Value v;
    assert(Parser::parse(s, v));
    return v;
}

int main() {
    // Ordinary numbers.
    assert(parse(R"({"p":42})").get("p")->as_int(-1) == 42);
    assert(parse(R"({"p":41.6})").get("p")->as_int(-1) == 42);
    assert(parse(R"({"p":-3})").get("p")->as_int(-1) == -3);

    // Non-finite: 1e999 overflows to inf; must not become an arbitrary volume.
    const Value inf = parse(R"({"p":1e999,"n":-1e999})");
    assert(inf.get("p")->as_int(7) == 7);
    assert(inf.get("n")->as_int(7) == 7);
    assert(inf.get("p")->as_i64(9) == 9);
    assert(inf.get("p")->as_double(0.5) == 0.5);

    // Out of range values clamp instead of wrapping (4294967298 used to become 2).
    assert(parse(R"({"p":4294967298})").get("p")->as_int(0) == 2147483647);
    assert(parse(R"({"p":-4294967298})").get("p")->as_int(0) == -2147483647 - 1);
    assert(parse(R"({"p":1e19})").get("p")->as_i64(0) == INT64_MAX);
    assert(parse(R"({"p":1e15})").get("p")->as_i64(0) == 1000000000000000LL);

    // Wrong types keep the default.
    assert(parse(R"({"p":"lots"})").get("p")->as_int(5) == 5);
    assert(parse(R"({"p":null})").get("p")->as_int(5) == 5);

    // Dumping a non-finite number stays valid JSON.
    assert(Value::make_num(inf.get("p")->num_val).dump() == "0");
    return 0;
}
