#pragma once
#include "utils/json_min.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace openstation {
// One sender per room. Independent of the control and microphone websocket.
class ConnectRoom {
    using V=json::Value;
    using string=std::string;
    struct Block { int64_t due; std::vector<int16_t> pcm; };
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Block> queue;
    string code;
    int owner=-1,late=0;
    int64_t until=0, last_due=-1, last_guest=-1;
    V songs=V::make_arr();
    std::deque<int> requests;
    void reset() {
        owner=-1;queue.clear();code.clear();until=0;last_due=-1;late=0;
        songs=V::make_arr();requests.clear();last_guest=-1;
        cv.notify_all();
    }
    void expire(int64_t now){if(until&&now>=until)reset();}
public:
    static int64_t clock_ms(){
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    bool enabled(){
        std::lock_guard<std::mutex> lk(mu);
        expire(clock_ms());
        return until>0;
    }
    V control(V req,int64_t now){
        std::lock_guard<std::mutex> lk(mu);
        expire(now);
        const auto op=req["op"].as_str();
        V out=V::make_obj();
        if(op=="open"){
            uint32_t random=0;
            if(!std::ifstream("/dev/urandom",std::ios::binary).read(reinterpret_cast<char*>(&random),4)){
                out["error"]=V::make_str("Не удалось создать код");return out;
            }
            reset();
            code=std::to_string(10000000u+random%90000000u);
            out["code"]=V::make_str(code);
            until=now+120000;
        }else if(op=="close")reset();
        else if(op=="guest"){
            out["songs"]=songs;
            if(auto* id=req.get("id");id){
                int n=id->as_int(-1);
                if(n<0||static_cast<size_t>(n)>=songs.arr_val.size()||
                   req["title"].as_str()!=songs.arr_val[n].as_str()||requests.size()>=12||
                   (last_guest>=0&&now-last_guest<3000)){
                    out["error"]=V::make_str("Подождите и обновите список");return out;
                }
                requests.push_back(n);last_guest=now;
            }
            return out;
        }
        out["paired"]=V::make_bool(owner>=0);
        out["seconds"]=V::make_int(std::max<int64_t>(0,until-now)/1000);
        out["late"]=V::make_int(late);
        return out;
    }
    void disconnect(int fd){
        std::lock_guard<std::mutex> lk(mu);
        if(owner==fd)reset();
    }
    // A block is exactly 80 ms of signed little-endian 48 kHz stereo, preceded
    // by the intended presentation timestamp in this receiver's monotonic clock.
    bool message(int fd,bool binary,const string& data,string& reply,int64_t now){
        std::lock_guard<std::mutex> lk(mu);
        expire(now);reply.clear();
        if(!until)return false;
        if(binary){
            if(fd!=owner||data.size()!=8+3840*4)return false;
            int64_t due=0;
            std::memcpy(&due,data.data(),8);
            if(due<now-60||due>now+2200||due<=last_due||queue.size()>=30){
                ++late;return true;
            }
            Block b{due,std::vector<int16_t>(7680)};
            std::memcpy(b.pcm.data(),data.data()+8,data.size()-8);
            queue.push_back(std::move(b));last_due=due;cv.notify_one();
            return true;
        }
        V req;
        if(data.size()>12000||!json::Parser::parse(data,req)||!req.is_obj())return false;
        const auto op=req["op"].as_str();
        V ack=V::make_obj();
        if(owner!=fd) {
            if(owner!=-1||op!="pair"||code.empty()||req["code"].as_str()!=code)return false;
            owner=fd;code.clear();until=now+4*3600000;
            ack["paired"]=V::make_bool(true);
        }else if(op=="stop"){
            queue.clear();last_due=-1;cv.notify_one();
        }else if(op=="catalog"){
            const auto& list=req["songs"];
            if(!list.is_arr()||list.arr_val.size()>40)return false;
            for(const auto& song:list.arr_val)
                if(!song.is_str()||song.as_str().empty()||song.as_str().size()>240)return false;
            songs=list;requests.clear();
        }else if(op=="ping"){
            ack["ping"]=req["ping"];
            ack["clock"]=V::make_int(now);
            ack["late"]=V::make_int(late);
            ack["add"]=V::make_arr();
            for(int id:requests)ack["add"].push(V::make_int(id));
            requests.clear();
        }else return false;
        reply=ack.dump(-1);
        return true;
    }
    bool take(int64_t now,std::vector<int16_t>& pcm){
        std::lock_guard<std::mutex> lk(mu);
        expire(now);
        while(!queue.empty()&&queue.front().due<=now){
            auto& block=queue.front();
            if(now-block.due>60){queue.pop_front();++late;continue;}
            pcm=std::move(block.pcm);queue.pop_front();return true;
        }
        return false;
    }
    void wait(){
        std::unique_lock<std::mutex> lk(mu);
        int64_t delay=queue.empty()?200:std::clamp<int64_t>(queue.front().due-clock_ms(),0,200);
        cv.wait_for(lk,std::chrono::milliseconds(delay));
    }
};
}
