#include "net/soundcloud_track_match.hpp"

#include <cassert>
#include <cstdio>
#include <string>

int main() {
    using namespace openstation::soundcloud;
    {
        const std::string html =
            R"(<html><script crossorigin src="https://a-v2.sndcdn.com/assets/0-abc123.js"></script>)"
            R"(<script crossorigin src="https://a-v2.sndcdn.com/assets/50-def456.js"></script></html>)";
        const auto scripts = extract_script_urls_from_html(html);
        assert(scripts.size() == 2);
        assert(scripts[0] == "https://a-v2.sndcdn.com/assets/50-def456.js");

        const std::string js = R"(foo=1,client_id:"7TU25ksePHAUljYcNwlDpH2HcSuW6ILQ",bar=2)";
        assert(extract_client_id_from_js(js) == "7TU25ksePHAUljYcNwlDpH2HcSuW6ILQ");
    }
    {
        assert(normalize_oauth_token("  OAuth 2-299999-123456-abcDEF  ") == "2-299999-123456-abcDEF");
        assert(normalize_oauth_token("oauth_token=2-299999-123456-xyz; path=/") == "2-299999-123456-xyz");
    }
    {
        openstation::json::Value t;
        const bool ok = openstation::json::Parser::parse(R"({
            "id": 972470395,
            "kind": "track",
            "title": "Test Track",
            "duration": 180000,
            "artwork_url": "https://i1.sndcdn.com/artworks-abc-large.jpg",
            "user": {"username": "DJ Test"},
            "media": {"transcodings": [
                {"url": "https://api-v2.soundcloud.com/media/1/stream/hls", "preset": "aac_160k",
                 "format": {"protocol": "hls", "mime_type": "audio/mp4; codecs=\"mp4a.40.2\""}},
                {"url": "https://api-v2.soundcloud.com/media/1/stream/prog", "preset": "mp3_128k",
                 "format": {"protocol": "progressive", "mime_type": "audio/mpeg"}}
            ]}
        })", t);
        assert(ok);
        const auto norm = normalize_track_json(t);
        assert(norm.get("id")->as_str() == "972470395");
        assert(norm.get("artist")->as_str() == "DJ Test");
        assert(norm.get("artworkUrl")->as_str() == "https://i1.sndcdn.com/artworks-abc-t500x500.jpg");
        assert(norm.get("protocol")->as_str() == "progressive");
        assert(norm.get("playable")->as_bool());
    }
    {
        openstation::json::Value drm;
        assert(openstation::json::Parser::parse(R"({
            "id": 2371740299,
            "kind": "track",
            "title": "Go+ Track",
            "user": {"username": "Label"},
            "media": {"transcodings": [
                {"url": "https://api-v2.soundcloud.com/media/2/cbc", "preset": "aac_160k",
                 "format": {"protocol": "cbc-encrypted-hls", "mime_type": "audio/mp4"}}
            ]}
        })", drm));
        const auto norm = normalize_track_json(drm);
        assert(norm.get("drmProtected")->as_bool());
        assert(!norm.get("playable")->as_bool());
    }
    {
        // Full HLS stream must strictly outscore a 30s Go+ progressive preview snip,
        // and Ogg/Opus streams must be skipped rather than labeled DRM or passed to MediaPlayer.
        openstation::json::Value t;
        assert(openstation::json::Parser::parse(R"({
            "id": 2454594033,
            "kind": "track",
            "title": "Full Track",
            "duration": 184000,
            "user": {"username": "Artist"},
            "media": {"transcodings": [
                {"url": "https://api-v2.soundcloud.com/media/1/prog-snip", "preset": "mp3_128k",
                 "snipped": true, "format": {"protocol": "progressive", "mime_type": "audio/mpeg"}},
                {"url": "https://api-v2.soundcloud.com/media/1/opus", "preset": "opus_0_0",
                 "snipped": false, "format": {"protocol": "hls", "mime_type": "audio/ogg; codecs=\"opus\""}},
                {"url": "https://api-v2.soundcloud.com/media/1/aac160", "preset": "aac_160k",
                 "snipped": false, "format": {"protocol": "hls", "mime_type": "audio/mp4; codecs=\"mp4a.40.2\""}}
            ]}
        })", t));
        const auto norm = normalize_track_json(t);
        assert(norm.get("playable")->as_bool());
        assert(!norm.get("drmProtected")->as_bool());
        assert(!norm.get("snip")->as_bool());
        assert(norm.get("protocol")->as_str() == "hls");
    }
    {
        // m.soundcloud.com inline __NEXT_DATA__ clientId & spaced cookie token normalization
        const std::string mobile_html = R"(<html><script id="__NEXT_DATA__">{"runtimeConfig":{"clientId":"KKzJxmw11tYpCs6T24P4uUYhqmjalG6M"}}</script></html>)";
        assert(extract_client_id_from_html(mobile_html) == "KKzJxmw11tYpCs6T24P4uUYhqmjalG6M");
        assert(normalize_oauth_token("oauth_token= 2-299999-123456-xyz ; path=/") == "2-299999-123456-xyz");
    }
    std::printf("soundcloud_music_test: OK\n");
    return 0;
}
