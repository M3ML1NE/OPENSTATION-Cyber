#include "system/alarm_schedule.hpp"

#include <cassert>
#include <ctime>

using namespace openstation;

static struct tm at(int wday, int hour, int min) {
    struct tm t {};
    t.tm_wday = wday;  // Sun=0
    t.tm_hour = hour;
    t.tm_min = min;
    return t;
}

int main() {
    // 1. Scan window: normal ticks look at the new minute only.
    assert(alarm_scan_from(1000, 1001) == 1001);
    // A loop that stalled for 3 minutes re-checks the skipped minutes...
    assert(alarm_scan_from(1000, 1003) == 1001);
    // ...but never more than the catch-up window back.
    assert(alarm_scan_from(1000, 1100) == 1100 - kAlarmCatchUpMinutes);
    // First tick after a (re)start looks back over the window (an OTA restart takes ~90 s).
    assert(alarm_scan_from(-1, 2000) == 2000 - kAlarmCatchUpMinutes);
    // Clock stepped backwards: nothing to scan on this tick.
    assert(alarm_scan_from(3000, 2990) > 2990);

    // 2. Matching: repeat days (Mon=0 in AlarmEntry, tm_wday Sun=0).
    AlarmEntry weekday;
    weekday.id = 1;
    weekday.time = "07:30";
    for (int d = 0; d < 5; ++d) weekday.days[d] = true;  // Mon..Fri
    assert(alarm_matches(weekday, at(1, 7, 30)));   // Monday
    assert(alarm_matches(weekday, at(5, 7, 30)));   // Friday
    assert(!alarm_matches(weekday, at(6, 7, 30)));  // Saturday
    assert(!alarm_matches(weekday, at(0, 7, 30)));  // Sunday
    assert(!alarm_matches(weekday, at(1, 7, 31)));
    weekday.enabled = false;
    assert(!alarm_matches(weekday, at(1, 7, 30)));

    AlarmEntry once;
    once.id = 2;
    once.time = "06:05";
    assert(alarm_is_one_shot(once));
    assert(alarm_matches(once, at(3, 6, 5)));
    assert(!alarm_matches(once, at(3, 6, 50)));

    // 3. Already rung (e.g. by the previous daemon instance) -> skipped during catch-up.
    std::vector<AlarmFired> fired{{1, 5000}, {2, 4000}};
    assert(alarm_already_fired(fired, 1, 5000));
    assert(!alarm_already_fired(fired, 1, 5001));
    assert(!alarm_already_fired(fired, 3, 5000));
    alarm_prune_fired(fired, 5003);
    assert(fired.size() == 1 && fired[0].id == 1);

    // 4. Persistence round trip; garbage lines are ignored.
    const auto text = alarm_fired_serialize({{7, 123456}, {8, 123457}});
    const auto back = alarm_fired_parse(text + "junk\n\n9\n");
    assert(back.size() == 2 && back[0].id == 7 && back[1].minute == 123457);
    assert(alarm_fired_parse("").empty());

    // 5. Music/radio query classification for wake alarms.
    {
        AlarmEntry a;
        a.sound = "chime";
        assert(classify_alarm_music(a).kind == AlarmMusicKind::Chime);
        a.sound = "wave";
        assert(classify_alarm_music(a).kind == AlarmMusicKind::MyWave);
        a.sound = "calm";
        assert(classify_alarm_music(a).kind == AlarmMusicKind::CalmWave);
        a.sound = "chime";
        a.music_query = "радио Европа Плюс";
        auto p1 = classify_alarm_music(a);
        assert(p1.kind == AlarmMusicKind::Radio && p1.query == "Европа Плюс");
        a.music_query = "DFM";
        auto p2 = classify_alarm_music(a);
        assert(p2.kind == AlarmMusicKind::MusicQuery && p2.query == "DFM");
        a.music_query = "Record fm";
        auto p3 = classify_alarm_music(a);
        assert(p3.kind == AlarmMusicKind::Radio && p3.query == "Record fm");
        a.music_query = "Моя волна";
        assert(classify_alarm_music(a).kind == AlarmMusicKind::MyWave);
        a.music_query = "Спокойная волна";
        assert(classify_alarm_music(a).kind == AlarmMusicKind::CalmWave);
        a.music_query = "Любимые треки";
        assert(classify_alarm_music(a).kind == AlarmMusicKind::Liked);
    }

    // 6. Days parsing, deduplicating upsert, and Cyrillic/time cancel matching.
    {
        const auto wd = parse_alarm_days_csv("1,2,3,4,5");
        assert(wd[0] && wd[4] && !wd[5] && !wd[6]);
        assert(parse_alarm_days_csv("будни") == wd);

        std::vector<AlarmEntry> list;
        AlarmEntry saved;
        bool replaced = false;
        assert(!upsert_alarm(list, 24, 0, "", "", {}, false, saved, replaced));
        assert(upsert_alarm(list, 7, 5, "Утро", "", {}, true, saved, replaced));
        assert(!replaced && list.size() == 1 && saved.time == "07:05" && saved.sound == "chime");
        const int first_id = saved.id;

        // Duplicate time + same days updates in place instead of piling duplicates.
        assert(upsert_alarm(list, 7, 5, "Бодрое утро", "радио Европа Плюс", {}, false, saved, replaced));
        assert(replaced && list.size() == 1 && saved.id == first_id);
        assert(saved.sound == "music" && saved.music_query == "радио Европа Плюс");

        assert(upsert_alarm(list, 8, 30, "Йога", "Моя волна", wd, true, saved, replaced));
        assert(!replaced && list.size() == 2 && saved.sound == "wave" && saved.music_query.empty());

        // Case-insensitive Cyrillic label match removes only Yoga alarm.
        assert(cancel_matching_alarms(list, "йога") == 1 && list.size() == 1);
        assert(cancel_matching_alarms(list, "7:05") == 1 && list.empty());
    }
    return 0;
}
