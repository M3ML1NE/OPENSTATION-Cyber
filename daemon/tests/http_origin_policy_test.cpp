#include "web/http_origin_policy.hpp"

#include <cassert>

int main() {
    using openstation::is_allowed_same_origin;

    assert(is_allowed_same_origin("", "192.168.1.50:8080"));
    assert(is_allowed_same_origin("http://192.168.1.50:8080", "192.168.1.50:8080"));
    assert(is_allowed_same_origin("HTTP://Station.Local:8080/", "station.local:8080"));
    assert(is_allowed_same_origin("https://192.168.1.50:8443", "192.168.1.50:8443"));

    assert(!is_allowed_same_origin("null", "192.168.1.50:8080"));
    assert(!is_allowed_same_origin("http://evil.example", "192.168.1.50:8080"));
    assert(!is_allowed_same_origin("http://192.168.1.50:8081", "192.168.1.50:8080"));
    assert(!is_allowed_same_origin("file://", "192.168.1.50:8080"));
    assert(!is_allowed_same_origin("http://192.168.1.50:8080", ""));

    return 0;
}
