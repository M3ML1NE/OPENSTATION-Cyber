#pragma once
#include "utils/json_min.hpp"
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace openstation::home {
using json::Value;
using std::string;

struct Measurement {
    string key, label;   // zb:<ieee>/temperature or ha:sensor.living_room/temperature
    double value;
    int64_t at;
};
struct Job {
    string id, name;
    Value steps;
    int64_t at = 0;
};
struct Result {
    Value body;
    int status = 200;
};

bool valid_rule(const Value& rule);
string reading_text(const Measurement& m);
std::vector<Measurement> from_ha(const Value& entities, int64_t now);

// No device I/O inside this class. Events, HTTP calls and voice requests share the same state.
class Engine {
public:
    explicit Engine(string dir);
    void ingest(const Measurement& m);
    void tick(int64_t now);
    bool next(Job& out, int64_t now);
    void finish(const Job& job, int failed, int64_t now);
    Result request(const Value& req, int64_t now);
    string voice(const string& phrase, int64_t now);
    bool ha_enabled();
    void ha_result(const Value& entities, bool ok, int64_t now);
    void flush(int64_t now, bool force = false);
    bool reading(const string& key, int64_t now, string& out);
private:
    struct Point { int64_t at; double value; };
    struct Series {
        Measurement last{};
        bool live=false;
        std::deque<Point> points;
    };
    string rules_path_, history_path_;
    std::mutex mu_, io_;
    std::map<string,Series> series_;
    std::map<string,bool> matched_;
    std::map<string,int64_t> fired_;
    std::deque<Job> pending_;
    std::deque<Value> log_;
    Value settings_=Value::make_obj(), targets_=Value::make_arr();
    bool dirty_=false, load_error_=false, history_error_=false;
    int64_t written_=0, last_ha_=0, last_tick_=-1;
    string ha_status_="off";
    void record_locked(const string&,const string&,int64_t);
    bool enqueue_locked(const Value&, int64_t, bool manual);
    void ingest_locked(const Measurement&);
    bool reading_locked(const string&,int64_t,string&);
    Value snapshot_locked(int64_t now);
    Result change_locked(const Value&, int64_t);
};
} // namespace openstation::home
