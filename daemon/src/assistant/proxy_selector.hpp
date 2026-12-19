#pragma once
#include "assistant/smart_dns.hpp"
#include <string>
#include <vector>

namespace openstation {
class TlsWsClient;

// Chooses an address belonging to the configured proxy host. Results are
// cached briefly; an empty result means no candidate passed the TLS probe.
std::string select_fast_proxy(const std::string& proxy_host, const std::string& ca_path,
                              bool force_refresh = false, const std::string& exclude = "");
// Reuse the route already selected for the active Gemini session, without a new
// DNS/TLS probe that could delay cancellation. Empty if no route is known.
std::string cached_proxy_address(const std::string& proxy_host);
void invalidate_proxy_selection(const std::string& proxy_host);
void set_smart_auto_preferred_ip(const std::string& ip);
bool is_proxy_route_preferred();
void set_proxy_route_preferred(bool preferred);

bool connect_best_proxy(TlsWsClient& client, const std::string& proxy_host,
                        const std::string& ws_path, const std::string& ca_path,
                        std::string& error, int timeout_ms);

// Probes all known DNS candidates in parallel: measures ICMP ping, resolves
// generativelanguage.googleapis.com over DoT/DoH/53 + Smart DNS proxy nodes,
// and verifies real Gemini Live setupComplete when api_key is provided.
std::vector<DnsProbeResult> probe_all_dns_for_gemini(const std::string& api_key,
                                                     const std::string& model,
                                                     const std::string& ca_path,
                                                     bool check_direct_too = false,
                                                     bool* direct_works_out = nullptr);
} // namespace openstation
