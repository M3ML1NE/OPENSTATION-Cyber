#include "assistant/smart_dns.hpp"
#include <cassert>
#include <vector>

int main() {
    const std::vector<unsigned char> question = {1,'x',0,0,1,0,1};
    assert(openstation::build_dns_a_question("generativelanguage.googleapis.com").size() == 39);
    std::vector<unsigned char> p = openstation::build_dns_query_packet(0x1234, question);
    p[2] = 0x81; p[3] = 0x80; p[6] = 0; p[7] = 1;
    const unsigned char answer[] = {0xc0,0x0c,0,1,0,1,0,0,0,30,0,4,144,31,159,147};
    p.insert(p.end(), answer, answer + sizeof(answer));
    auto valid = openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1234, question);
    assert(valid.size() == 1 && valid[0] == "144.31.159.147");
    assert(openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1235, question).empty());
    assert(openstation::parse_smart_dns_reply(p.data(), p.size() - 1, 0x1234, question).empty());
    p[13] = 'y';
    assert(openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1234, question).empty());
    p[13] = 'x'; p[p.size()-4] = 127;
    assert(openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1234, question).empty());

    // CNAME followed by A record, plus rejection of 0.0.0.0 sinkhole
    std::vector<unsigned char> cname_pkt = openstation::build_dns_query_packet(0, question);
    cname_pkt[2] = 0x81; cname_pkt[3] = 0x80; cname_pkt[6] = 0; cname_pkt[7] = 3;
    const unsigned char cname_rr[] = {0xc0,0x0c,0,5,0,1,0,0,0,60,0,3,1,'p',0};
    const unsigned char sink_rr[]  = {0xc0,0x0c,0,1,0,1,0,0,0,60,0,4,0,0,0,0};
    const unsigned char real_rr[]  = {0xc0,0x0c,0,1,0,1,0,0,0,60,0,4,153,80,200,170};
    cname_pkt.insert(cname_pkt.end(), cname_rr, cname_rr + sizeof(cname_rr));
    cname_pkt.insert(cname_pkt.end(), sink_rr, sink_rr + sizeof(sink_rr));
    cname_pkt.insert(cname_pkt.end(), real_rr, real_rr + sizeof(real_rr));
    auto cname_ips = openstation::parse_smart_dns_reply(cname_pkt.data(), cname_pkt.size(), 0, question);
    assert(cname_ips.size() == 1 && cname_ips[0] == "153.80.200.170");

    // DoH base64url encoding check for generativelanguage.googleapis.com
    auto g_pkt = openstation::build_dns_query_packet(0, openstation::build_dns_a_question("generativelanguage.googleapis.com"));
    assert(openstation::base64url_encode_nopad(g_pkt.data(), g_pkt.size()) ==
           "AAABAAABAAAAAAAAEmdlbmVyYXRpdmVsYW5ndWFnZQpnb29nbGVhcGlzA2NvbQAAAQAB");

    // Pick lowest-ping DNS where Gemini works; never pick faster non-working DNS
    std::vector<openstation::DnsProbeResult> candidates = {
        {"xbox-dns.ru", "Xbox DNS", true, 19, -1, false, "", "blocked"},
        {"dns.comss.one", "Comss DNS", true, 32, 42, false, "", "1007"},
        {"free.pereval.top", "Pereval", true, 89, 510, true, "153.80.200.170", ""},
        {"dns.malw.link", "Malw DNS", true, 46, 300, true, "179.254.166.171", ""},
    };
    assert(openstation::pick_best_dns_index(candidates, true) == 3); // 46ms malw wins over 89ms pereval when both work
    candidates[3].gemini_ok = false;
    assert(openstation::pick_best_dns_index(candidates, true) == 2); // 89ms pereval wins when others fail Gemini
    candidates[2].gemini_ok = false;
    assert(openstation::pick_best_dns_index(candidates, true) == candidates.size());
    assert(openstation::pick_best_dns_index(candidates, false) == 0); // fallback smart DNS ping when require_gemini=false
    return 0;
}
