#include "web/connect_room.hpp"
#include "config.hpp"
#include <cassert>
#include <cstdio>
using namespace openstation;
using V=json::Value;
V read(const std::string& data){
    V v;
    assert(json::Parser::parse(data,v));
    return v;
}
int main(){
    ConnectRoom first,second;
    std::string reply;
    auto join=[&](ConnectRoom& room,int64_t start){
        auto pair=read(R"({"op":"pair","code":"bad"})");
        assert(!room.message(1,false,pair.dump(-1),reply,start));
        auto r=room.control(read(R"({"op":"open"})"),start);
        assert(!room.message(1,false,pair.dump(-1),reply,start));
        pair["code"]=r["code"];
        assert(room.message(7,false,pair.dump(-1),reply,start));
        assert(!room.message(1,false,pair.dump(-1),reply,start));
        assert(room.message(7,false,R"({"op":"ping","ping":17})",reply,start));
        assert(read(reply)["clock"].as_i64()==start);
    };
    join(first,10000);join(second,19050);
    std::vector<int16_t> pcm;
    for(int i=0;i<100;++i){
        std::string audio(15368,'\0');
        const int64_t due=10500+i*80;
        auto feed=[&](ConnectRoom& room,int64_t t){
            std::memcpy(audio.data(),&t,8);
            audio[8]=i;
            assert(room.message(7,true,audio,reply,t-500));
            assert(room.message(7,true,audio,reply,t-490)); // duplicate
            assert(!room.take(t-1,pcm)&&room.take(t,pcm)&&pcm.size()==7680&&pcm[0]==i);
            assert(!room.take(t,pcm));
        };
        feed(first,due);feed(second,due+9050);
    }
    assert(first.message(7,false,R"({"op":"catalog","songs":["Track"]})",reply,19000));
    auto add=read(R"({"op":"guest","id":0,"title":"Track"})");
    assert(!first.control(add,19001).get("error"));
    assert(first.control(add,19002).get("error"));
    assert(first.message(7,false,R"({"op":"ping","ping":18})",reply,20000));
    assert(read(reply)["add"].arr_val.size()==1);
    first.disconnect(7);
    assert(first.control(add,20100)["songs"].arr_val.empty());
    assert(!second.message(7,false,R"({"op":"ping"})",reply,19051+4*3600000));
    DaemonConfig cfg;
    cfg.from_json(read(R"({"night":{"enabled":true,"start":1380,"end":420,"light":-4,"volume":24},"alarms":[{"time":"07:25","morning":true}]})"));
    assert(cfg.night.active(1380)&&cfg.night.active(419)&&!cfg.night.active(420)&&!cfg.night.active(1379));
    assert(cfg.night.light==1&&cfg.alarms[0].morning);
    cfg.led_screen.pixel_frames=std::string(3200,'1');
    cfg.led_screen.face_style="pixels";
    DaemonConfig next;
    next.from_json(cfg.to_json());
    assert(next.alarms[0].morning&&next.led_screen.pixel_frames.size()==3200&&next.night.volume==24);
    next.led_screen.pixel_frames[0]='x';next.sanitize_and_validate();
    assert(next.led_screen.pixel_frames.empty()&&next.led_screen.face_style=="auto");
    puts("CONNECT_ROOM_OK");
}
