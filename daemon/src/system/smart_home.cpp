#include "system/smart_home.hpp"
#include "utils/text.hpp"
#include <algorithm>
#include <cerrno>
#include <ctime>
#include <fstream>
#include <set>
#include <unistd.h>

namespace openstation::home {
namespace {
using V = Value;
constexpr int64_t week=7*86400, bin=600, fresh=3600;
const V& field(const V& o,const char* key) {
    static const V empty{};
    const auto* v=o.get(key);
    return v ? *v : empty;
}
string str(const V& o,const char* key) {return field(o,key).as_str();}
bool one(const string& s,std::initializer_list<string> options) {
    return std::find(options.begin(),options.end(),s)!=options.end();
}
bool text_ok(const string& s,size_t limit) {
    return !s.empty() && s.size()<=limit && s.front()!=' ' && s.back()!=' ' &&
        std::none_of(s.begin(),s.end(),[](unsigned char c){return c<32;});
}
bool id_ok(const string& s) {
    return !s.empty() && s.size()<=96 && s.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyz0123456789_-")==string::npos;
}
bool zb_id(const string& id) {
    return id.size()==21 && id.rfind("zb:0x",0)==0 && id.find_first_not_of("0123456789abcdef",5)==string::npos;
}
string domain(const string& id) {
    auto dot=id.find('.');
    if(id.rfind("ha:",0)!=0 || dot==id.npos || !id_ok(id.substr(dot+1)))return {};
    return id.substr(3,dot-3);
}
string metric(const string& key){return key.substr(key.rfind('/')+1);}
bool numeric(const string& kind) {return one(kind,{"temperature","humidity","power","energy"});}
bool sensor_key(const string& s) {
    auto cut=s.find('/');
    if(cut==s.npos || cut!=s.rfind('/'))return false;
    auto id=s.substr(0,cut), m=metric(s);
    if(!numeric(m) && !one(m,{"open","motion","on","battery","light"}))return false;
    return zb_id(id)||one(domain(id),{"sensor","binary_sensor","switch","light","fan"});
}
bool in_range(const string& m,double x) {
    if(!std::isfinite(x))return false;
    if(m=="temperature")return x>=-100 && x<=200;
    if(m=="humidity"||m=="battery")return x>=0 && x<=100;
    if(m=="power")return x>=-100000 && x<=100000 && x!=-32768;
    if(m=="energy"||m=="light")return x>=0 && x<1e10;
    return x==0||x==1;
}
bool valid_step(const V& a) {
    const auto op=str(a,"op"), target=str(a,"target");
    const auto& n=field(a,"value");
    auto percent=[&](){return n.is_num() && n.num_val>=0 && n.num_val<=100 && n.num_val==n.as_int();};
    if(op=="volume")return percent();
    if(op=="matrix"||op=="say")return text_ok(str(a,"text"),160);
    if(op=="read")return sensor_key(target);
    if(op=="animation")return one(target,{"face_cat","face_robot","face_classic","face_kawaii","wind","sea_storm"});
    if(target.size()>=4 && target.compare(target.size()-4,4,".all")==0)return false;
    if(op=="scene")return domain(target)=="scene";
    if(op=="brightness")return percent() && (zb_id(target)||domain(target)=="light");
    return (op=="on"||op=="off") && (zb_id(target)||one(domain(target),{"light","switch","fan"}));
}
bool load(const string& path,V& out){
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if(!in || in.tellg()<1 || in.tellg()>5*1024*1024)return false;
    string s(static_cast<size_t>(in.tellg()),'\0');
    in.seekg(0);
    return in.read(s.data(),s.size()) && json::Parser::parse(s,out);
}
bool write_atomic(const string& path,const string& s) {
    const auto tmp=path+".tmp";
    FILE* f=fopen(tmp.c_str(),"wb");
    if(!f)return false;
    bool ok=fwrite(s.data(),1,s.size(),f)==s.size() && fflush(f)==0 && fsync(fileno(f))==0;
    if(fclose(f)!=0)ok=false;
    if(ok && rename(tmp.c_str(),path.c_str())==0)return true;
    unlink(tmp.c_str());
    return false;
}
Result error(string msg,int status=400){
    V e=V::make_obj();e["error"]=V::make_str(std::move(msg));return {e,status};
}
bool matches(const V& r,double value){
    const auto trigger=str(r,"trigger");
    if(trigger=="rise"||trigger=="fall")return (value>0)==(trigger=="rise");
    if(trigger=="above")return value>field(r,"threshold").as_double();
    if(trigger=="below")return value<field(r,"threshold").as_double();
    return false;
}
bool valid_doc(const V& doc){
    const auto& rules=field(doc,"rules");
    if(!rules.is_arr() || rules.arr_val.size()>40 || !field(doc,"ha").is_bool() ||
       !field(doc,"rev").is_num())return false;
    std::set<string> names,ids;
    for(const auto& r:rules.arr_val) {
        if(!valid_rule(r)||!ids.insert(str(r,"id")).second||
           !names.insert(ascii_and_ru_lower(str(r,"name"))).second)return false;
    }
    return doc.dump(-1).size()<128*1024;
}
} // namespace

bool valid_rule(const V& r){
    if(!id_ok(str(r,"id"))||!text_ok(str(r,"name"),80)||!field(r,"enabled").is_bool())return false;
    const auto type=str(r,"trigger");
    if(type=="time"){
        auto t=str(r,"time");
        if(t.size()!=5||t[2]!=':'||t.find_first_not_of("0123456789:")!=string::npos||
            t.find(':')!=2||t.rfind(':')!=2||t.substr(0,2)>"23"||t.substr(3)>"59")return false;
        int days=field(r,"days").as_int();
        if(days<1||days>127)return false;
    }else if(type!="manual"){
        const auto key=str(r,"source"), m=metric(key);
        if(!sensor_key(key))return false;
        if(one(m,{"open","motion","on"})){
            if(!one(type,{"rise","fall"}))return false;
        }else if(!one(type,{"above","below"})||!in_range(m,field(r,"threshold").as_double(NAN)))return false;
    }
    const auto& actions=field(r,"actions");
    return actions.is_arr() && actions.arr_val.size()>=1 && actions.arr_val.size()<=10 &&
        std::all_of(actions.arr_val.begin(),actions.arr_val.end(),valid_step);
}

string reading_text(const Measurement& m) {
    auto k=metric(m.key);
    if(k=="motion")return m.value ? "ДВИЖЕНИЕ" : "ПОКОЙ";
    if(k=="open")return m.value ? "ОТКРЫТО" : "ЗАКРЫТО";
    if(k=="on")return m.value ? "ВКЛ" : "ВЫКЛ";
    char value[64];
    snprintf(value,sizeof(value),k=="energy"?"%.3f":"%.1f",m.value);
    return string(value)+(k=="temperature"?" C":k=="power"?" ВТ":k=="energy"?" КВТ Ч":k=="light"?" ЛК":"%");
}

std::vector<Measurement> from_ha(const V& entities,int64_t now){
    std::vector<Measurement> out;
    for(const auto& e:entities.arr_val) {
        string id="ha:"+str(e,"entity_id"), dc=str(e,"device_class"), raw=str(e,"state"), unit=str(e,"unit");
        string d=domain(id);
        double x;
        if(d=="sensor"){
            char* end=nullptr;
            x=strtod(raw.c_str(),&end);
            if(end==raw.c_str()||end!=raw.c_str()+raw.size()||!std::isfinite(x))continue;
            if(dc=="temperature"&&unit=="°F")x=(x-32)*5/9;
            else if(dc=="temperature"&&unit!="°C"&&unit!="C")continue;
            if(dc=="power"&&unit=="kW")x*=1000;
            else if(dc=="power"&&unit!="W")continue;
            if(dc=="energy"&&unit=="Wh")x/=1000;
            else if(dc=="energy"&&unit!="kWh")continue;
            if(dc=="humidity"&&unit!="%")continue;
            if(!numeric(dc))continue;
        }else{
            if(!one(raw,{"on","off"}))continue;
            x=raw=="on";
            if(one(d,{"switch","fan","light"}))dc="on";
            else if(d=="binary_sensor"&&one(dc,{"door","window","opening"}))dc="open";
            else if(d=="binary_sensor"&&one(dc,{"motion","occupancy","presence"}))dc="motion";
            else continue;
        }
        if(in_range(dc,x))out.push_back({id+"/"+dc,str(e,"name"),x,now});
    }
    return out;
}

Engine::Engine(string dir):rules_path_(dir+"/home_rules.json"),history_path_(dir+"/home_history.json") {
    settings_["rev"]=V::make_int(0);
    settings_["ha"]=V::make_bool(false);
    settings_["rules"]=V::make_arr();
    V saved;
    if(access(rules_path_.c_str(),F_OK)==0){
        if(load(rules_path_,saved)&&valid_doc(saved))settings_=std::move(saved);
        else load_error_=true;
    }
    if(field(settings_,"ha").as_bool())ha_status_="waiting";
    if(access(history_path_.c_str(),F_OK)!=0)return;
    V data;
    if(!load(history_path_,data)||!data.is_arr()){history_error_=true;return;}
    const int64_t now=time(nullptr);
    for(const auto& item:data.arr_val){
        const auto key=str(item,"key"),kind=metric(key);
        if(!sensor_key(key)||!numeric(kind)||series_.size()>=96)continue;
        auto& s=series_[key];
        for(const auto& p:field(item,"points").arr_val){
            if(p.arr_val.size()!=2)continue;
            int64_t at=p.arr_val[0].as_i64();
            double value=p.arr_val[1].as_double(NAN);
            if(at<=now-week||at>now||!in_range(kind,value)||at<=s.last.at)continue;
            s.last={key,str(item,"label"),value,at};
            s.points.push_back({at,value});
            if(s.points.size()>1008)s.points.pop_front();
        }
        if(s.points.empty())series_.erase(key);
    }
}

void Engine::record_locked(const string& name,const string& result,int64_t now){
    V e=V::make_obj();
    e["name"]=V::make_str(name);e["status"]=V::make_str(result);e["at"]=V::make_int(now);
    log_.push_front(std::move(e));
    if(log_.size()>20)log_.pop_back();
}

bool Engine::enqueue_locked(const V& rule,int64_t now,bool manual){
    if(!field(rule,"enabled").as_bool())return false;
    const auto id=str(rule,"id");
    const auto prev=fired_.find(id);
    if(prev!=fired_.end() && now>=prev->second && now-prev->second<(manual?2:60))return false;
    if(pending_.size()>=24){record_locked(str(rule,"name"),"Очередь занята",now);return false;}
    pending_.push_back({id,str(rule,"name"),field(rule,"actions"),now});
    fired_[id]=now;
    return true;
}

void Engine::ingest(const Measurement& m) {
    std::lock_guard<std::mutex> lk(mu_);
    ingest_locked(m);
}

void Engine::ingest_locked(const Measurement& m){
    const auto kind=metric(m.key);
    if(m.at<1609459200 || !sensor_key(m.key)||!in_range(kind,m.value))return;
    if(series_.size()>=96&&!series_.count(m.key))return;
    auto& series=series_[m.key];
    if(series.last.at>m.at)return;
    // A sleeping Zigbee contact may only report when it changes.
    const bool event=m.key.rfind("zb:",0)==0&&one(kind,{"open","on","motion"});
    const bool reset=!series.live||(!event&&m.at-series.last.at>(m.key.rfind("ha:",0)==0?90:fresh));
    series.live=true;
    series.last=m;
    if(series.last.label.size()>240)series.last.label=m.key;
    if(numeric(kind)){
        auto& pts=series.points;
        if(!pts.empty()&&pts.back().at/bin==m.at/bin)pts.pop_back();
        pts.push_back({m.at,m.value});
        while(pts.size()>1008||pts.front().at<=m.at-week)pts.pop_front();
        dirty_=true;
    }
    for(const auto& r:settings_["rules"].arr_val){
        if(!field(r,"enabled").as_bool()||str(r,"source")!=m.key)continue;
        const auto id=str(r,"id");
        const bool active=matches(r,m.value);
        // Never fire from cached values, initial sync or repeated reports.
        auto it=matched_.find(id);
        if(!reset&&active&&it!=matched_.end()&&!it->second)enqueue_locked(r,m.at,false);
        matched_[id]=active;
    }
}

void Engine::tick(int64_t now){
    std::lock_guard<std::mutex> lk(mu_);
    if(now<1609459200||last_tick_==now/60)return;
    bool initial=last_tick_<0;
    last_tick_=now/60;
    for(auto it=series_.begin();it!=series_.end();){
        auto& pts=it->second.points;
        while(!pts.empty()&&pts.front().at<=now-week){pts.pop_front();dirty_=true;}
        if(it->second.last.at<=now-week)it=series_.erase(it);else ++it;
    }
    // A daemon restart during the scheduled minute must not replay its actions.
    if(initial)return;
    time_t ts=now;tm local{};
    if(!localtime_r(&ts,&local))return;
    char hhmm[6];strftime(hhmm,sizeof(hhmm),"%H:%M",&local);
    int day=1<<((local.tm_wday+6)%7);
    for(const auto& r:settings_["rules"].arr_val){
        if(str(r,"trigger")=="time"&&str(r,"time")==hhmm&&(field(r,"days").as_int()&day))
            enqueue_locked(r,now,false);
    }
}

bool Engine::next(Job& out,int64_t now){
    std::lock_guard<std::mutex> lk(mu_);
    while(!pending_.empty()){
        out=std::move(pending_.front());pending_.pop_front();
        if(now>=out.at && now-out.at<=90)return true;
        record_locked(out.name,"Пропущено по таймауту",now);
    }
    return false;
}
void Engine::finish(const Job& job,int failed,int64_t now){
    std::lock_guard<std::mutex> lk(mu_);
    record_locked(job.name,failed?"Ошибок действий — "+std::to_string(failed):"Команды отправлены",now);
}

bool Engine::ha_enabled(){
    std::lock_guard<std::mutex> lk(mu_);
    return settings_["ha"].as_bool();
}
void Engine::ha_result(const V& entities,bool ok,int64_t now){
    std::lock_guard<std::mutex> lk(mu_);
    if(!settings_["ha"].as_bool())return;
    if(!ok){
        ha_status_="error";
        for(const auto& r:settings_["rules"].arr_val)
            if(str(r,"source").rfind("ha:",0)==0)matched_.erase(str(r,"id"));
        return;
    }
    ha_status_="ok";last_ha_=now;targets_=V::make_arr();
    std::set<string> active;
    for(const auto& m:from_ha(entities,now)){ingest_locked(m);active.insert(m.key);}
    for(const auto& r:settings_["rules"].arr_val){
        auto key=str(r,"source");
        if(key.rfind("ha:",0)==0&&!active.count(key))matched_.erase(str(r,"id"));
    }
    for(const auto& e:entities.arr_val){
        auto id="ha:"+str(e,"entity_id");
        if(!one(domain(id),{"light","switch","fan","scene"}))continue;
        V a=V::make_obj();
        a["id"]=V::make_str(id);a["name"]=field(e,"name");a["state"]=field(e,"state");
        targets_.push(std::move(a));
        if(targets_.arr_val.size()>=256)break;
    }
}
bool Engine::reading_locked(const string& key,int64_t now,string& out){
    auto it=series_.find(key);
    if(it==series_.end())return false;
    const auto& m=it->second.last;
    if(now<m.at||now-m.at>fresh)return false;
    if(key.rfind("ha:",0)==0&&(ha_status_!="ok"||m.at!=last_ha_||now-m.at>90))return false;
    out=reading_text(m);return true;
}
bool Engine::reading(const string& key,int64_t now,string& out){
    std::lock_guard<std::mutex> lk(mu_);
    return reading_locked(key,now,out);
}
V Engine::snapshot_locked(int64_t now){
    V out=settings_;
    out["now"]=V::make_int(now);
    out["haStatus"]=V::make_str(ha_status_);
    out["haDevices"]=targets_;
    out["historyError"]=V::make_bool(history_error_);
    out["log"]=V::make_arr();
    for(const auto& e:log_)out["log"].push(e);
    out["sensors"]=V::make_arr();
    for(const auto& [key,s]:series_){
        V item=V::make_obj();
        item["key"]=V::make_str(key);item["label"]=V::make_str(s.last.label);
        item["at"]=V::make_int(s.last.at);item["value"]=V::make_num(s.last.value);
        string reading;
        item["fresh"]=V::make_bool(reading_locked(key,now,reading));
        out["sensors"].push(std::move(item));
    }
    return out;
}

Result Engine::change_locked(const V& req,int64_t now){
    const auto op=str(req,"op");
    if(field(req,"rev").as_i64(-1)!=settings_["rev"].as_i64())
        return error("Настройки изменились в другой вкладке. Обновите список.",409);
    auto next=settings_;
    auto& rules=next["rules"].arr_val;
    const auto& rule=field(req,"rule");
    const auto id=op=="save"?str(rule,"id"):str(req,"id");
    auto it=std::find_if(rules.begin(),rules.end(),[&](const V& r){return str(r,"id")==id;});
    if(op=="save"){
        if(!valid_rule(rule))return error("Проверьте название, условие и действия");
        if(it==rules.end())rules.push_back(rule);else *it=rule;
    }else if(op=="ha"&&field(req,"enabled").is_bool())next["ha"]=field(req,"enabled");
    else if(it!=rules.end()&&op=="delete")rules.erase(it);
    else if(it!=rules.end()&&op=="toggle")(*it)["enabled"]=V::make_bool(!field(*it,"enabled").as_bool());
    else return error("Нет такого правила или действия");
    next["rev"]=V::make_int(settings_["rev"].as_i64()+1);
    if(!valid_doc(next))return error("Названия должны быть уникальными. Доступно до 40 правил.");
    if(!write_atomic(rules_path_,next.dump(-1)))return error("Не удалось сохранить правила",500);
    settings_=std::move(next);
    if(op=="ha"){
        ha_status_=settings_["ha"].as_bool()?"waiting":"off";
        targets_=V::make_arr();last_ha_=0;
        for(const auto& r:settings_["rules"].arr_val)
            if(str(r,"source").rfind("ha:",0)==0)matched_.erase(str(r,"id"));
    }else{
        matched_.erase(id);fired_.erase(id);
        for(const auto& r:settings_["rules"].arr_val){
            if(str(r,"id")!=id||!field(r,"enabled").as_bool())continue;
            const auto key=str(r,"source");
            const auto s=series_.find(key);
            string reading;
            if(s!=series_.end()&&s->second.live&&reading_locked(key,now,reading))
                matched_[id]=matches(r,s->second.last.value);
        }
        pending_.erase(std::remove_if(pending_.begin(),pending_.end(),[&](const Job& j){return j.id==id;}),pending_.end());
    }
    return {snapshot_locked(now)};
}

Result Engine::request(const V& req,int64_t now){
    std::lock_guard<std::mutex> lk(mu_);
    if(load_error_)return error("Не удалось прочитать файл правил. Запись отключена.",500);
    auto op=str(req,"op");
    if(op=="status")return {snapshot_locked(now)};
    if(op=="run"){
        for(const auto& r:settings_["rules"].arr_val)if(str(r,"id")==str(req,"id")){
            if(!enqueue_locked(r,now,true))return error("Правило выключено или уже запускалось",409);
            return {V::make_obj(),202};
        }
        return error("Правило не найдено",404);
    }
    if(op=="history"){
        V out=V::make_obj();out["points"]=V::make_arr();
        auto it=series_.find(str(req,"key"));
        if(it!=series_.end())for(const auto& p:it->second.points){
            if(p.at<=now-week)continue;
            V pair=V::make_arr();pair.push(V::make_int(p.at));pair.push(V::make_num(p.value));
            out["points"].push(std::move(pair));
        }
        return {std::move(out)};
    }
    return change_locked(req,now);
}

string Engine::voice(const string& phrase,int64_t now){
    std::lock_guard<std::mutex> lk(mu_);
    for(const auto& r:settings_["rules"].arr_val){
        if(str(r,"trigger")!="manual"||ascii_and_ru_lower(str(r,"name"))!=ascii_and_ru_lower(phrase))continue;
        return enqueue_locked(r,now,true)?"Запускаю сценарий":"Сценарий выключен или уже запущен";
    }
    return {};
}

void Engine::flush(int64_t now,bool force){
    std::lock_guard<std::mutex> io(io_);
    std::map<string,Series> snapshot;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if(!dirty_||(!force&&now>=written_&&now-written_<bin))return;
        snapshot=series_;
        written_=now;dirty_=false;
    }
    // Serialize one sensor at a time outside the event lock.
    string doc="[";
    for(const auto& [key,s]:snapshot){
        if(s.points.empty())continue;
        V item=V::make_obj();item["key"]=V::make_str(key);item["label"]=V::make_str(s.last.label);
        item["points"]=V::make_arr();
        for(const auto& p:s.points){
            if(p.at<=now-week)continue;
            V pair=V::make_arr();pair.push(V::make_int(p.at));pair.push(V::make_num(p.value));
            item["points"].push(std::move(pair));
        }
        if(item["points"].arr_val.empty())continue;
        if(doc.size()>1)doc+=",";
        doc+=item.dump(-1);
    }
    doc+="]";
    bool ok=write_atomic(history_path_,doc);
    std::lock_guard<std::mutex> lk(mu_);
    history_error_=!ok;
    if(!ok)dirty_=true;
}
} // namespace openstation::home
