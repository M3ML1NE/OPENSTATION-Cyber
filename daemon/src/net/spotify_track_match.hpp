#pragma once

#include "utils/text.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace openstation {

struct SpotifyTrackRequest {
    std::string query;
    std::string title;
    std::string artist;

    std::string search_term() const {
        if (title.empty() && artist.empty()) return query;
        if (title.empty()) return "artist:" + artist;
        if (artist.empty()) return "track:" + title;
        return "track:" + title + " artist:" + artist;
    }
};

inline std::string spotify_catalog_name(const std::string& value) {
    std::string result;
    for (unsigned char c : ascii_and_ru_lower(value)) {
        if (c >= 0x80 || std::isalnum(c)) {
            result.push_back(static_cast<char>(c));
        } else if (!result.empty() && result.back() != ' ') {
            result.push_back(' ');
        }
    }
    if (!result.empty() && result.back() == ' ') result.pop_back();
    return result;
}

inline bool spotify_track_matches(const SpotifyTrackRequest& request, const std::string& title,
                                  const std::vector<std::string>& artists) {
    const auto full_title = spotify_catalog_name(title);
    // Spotify commonly appends edition or featured-artist metadata to a track name.
    const auto suffix = std::min(title.find(" ("), std::min(title.find(" ["), title.find(" - ")));
    const auto base_title = spotify_catalog_name(title.substr(0, suffix));
    const auto requested_title = spotify_catalog_name(request.title);
    const auto requested_artist = spotify_catalog_name(request.artist);
    const auto term = spotify_catalog_name(request.query);
    const auto title_matches = [&](const std::string& name) { return full_title == name || base_title == name; };

    if (!request.title.empty() && (requested_title.empty() || !title_matches(requested_title))) return false;
    if (!request.artist.empty()) {
        return !requested_artist.empty() && std::any_of(artists.begin(), artists.end(), [&](const std::string& artist) {
            return spotify_catalog_name(artist) == requested_artist;
        });
    }
    if (!requested_title.empty()) return true;
    if (term.empty()) return false;
    if (title_matches(term)) return true;

    return std::any_of(artists.begin(), artists.end(), [&](const std::string& artist) {
        const auto name = spotify_catalog_name(artist);
        if (name.empty()) return false;
        return term == name || term == full_title + " " + name || term == base_title + " " + name ||
               term == name + " " + full_title || term == name + " " + base_title;
    });
}

} // namespace openstation
