#pragma once

#include "utils/json_min.hpp"
#include <string_view>

namespace openstation {

/**
 * Gemini Live v1beta FunctionResponse.scheduling = "SILENT" requires the
 * corresponding FunctionDeclaration to carry behavior = "NON_BLOCKING".
 * Pure query/search/diagnostic tools remain BLOCKING so the model waits cleanly
 * for their output before replying.
 */
inline bool is_non_blocking_tool_name(std::string_view name) {
    return name == "set_volume" ||
           name == "music_control" ||
           name == "radio_control" ||
           name == "manage_timer" ||
           name == "set_alarm" ||
           name == "tv_hdmi_cec" ||
           name == "remote_control" ||
           name == "set_led_ring" ||
           name == "set_led_screen" ||
           name == "show_screen_banner" ||
           name == "draw_led_icon" ||
           name == "new_year_mood" ||
           name == "stop_assistant";
}

inline bool tool_failed(const json::Value& res) {
    const auto* ok = res.get("ok");
    const auto* err = res.get("error");
    return (ok && ok->is_bool() && !ok->as_bool()) ||
           (err && !err->as_str().empty());
}

/**
 * Decides whether a Gemini Live toolResponse FunctionResponse entry should carry
 * `"scheduling": "SILENT"`. Only valid for NON_BLOCKING tool declarations.
 *
 * Returns true on success when either:
 *   1. The tool explicitly returned `silent == true` (e.g. volume / music / radio controls), OR
 *   2. The model already spoke in the current turn (`model_spoke_this_turn == true`), so emitting
 *      another confirmation reply after the tool returns would double-speak.
 */
inline bool should_use_silent_scheduling(std::string_view name,
                                         const json::Value& res,
                                         bool model_spoke_this_turn,
                                         bool any_tool_error) {
    if (!is_non_blocking_tool_name(name)) return false;
    if (any_tool_error || tool_failed(res)) return false;
    const auto* sl = res.get("silent");
    if (sl && sl->as_bool(false)) return true;
    return model_spoke_this_turn;
}

} // namespace openstation
