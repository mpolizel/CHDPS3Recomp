// upnp.h - ask the router to forward ports to this PC (UPnP IGD), for Host a game.
//
// Plain sockets, no library: SSDP finds the router (a multicast M-SEARCH on
// the LAN), its description names the WANIPConnection (or WANPPPConnection)
// service, and SOAP calls on that service add and delete port mappings and
// read the router's own internet address. Every call blocks with short
// timeouts, so run it off the UI thread. Needs WSAStartup done.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <string>
#include <vector>
#include <cstring>

namespace upnp {

struct Gateway {
    std::string control;      // http://192.168.0.1:5000/ctl/IPConn
    std::string service;      // urn:schemas-upnp-org:service:WANIPConnection:1
    std::string local_ip;     // this PC's address towards the router
};

struct Url { std::string host, path; int port = 80; };

inline bool parse_url(const std::string& u, Url& out)
{
    if (u.compare(0, 7, "http://") != 0) return false;
    size_t hs = 7, ps = u.find('/', hs);
    std::string hp = u.substr(hs, ps == std::string::npos ? std::string::npos : ps - hs);
    out.path = ps == std::string::npos ? "/" : u.substr(ps);
    size_t c = hp.find(':');
    out.host = hp.substr(0, c);
    out.port = c == std::string::npos ? 80 : atoi(hp.c_str() + c + 1);
    return !out.host.empty() && out.port > 0 && out.port < 65536;
}

inline std::string lower(std::string s)
{
    for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

// The text between <tag> and </tag> (namespace prefixes on the tag allowed), from pos.
inline std::string xml_value(const std::string& x, const std::string& tag, size_t from = 0, size_t* at = nullptr)
{
    size_t p = from;
    for (;;) {
        p = x.find(tag + ">", p);
        if (p == std::string::npos) return "";
        size_t lt = x.rfind('<', p);
        if (lt != std::string::npos && x[lt + 1] != '/' &&
            (lt + 1 == p || x.substr(lt + 1, p - lt - 1).find_first_of(" >/") == std::string::npos)) {
            size_t s = p + tag.size() + 1, e = x.find("</", s);
            if (e == std::string::npos) return "";
            if (at) *at = e;
            std::string v = x.substr(s, e - s);
            size_t a = v.find_first_not_of(" \t\r\n"), b = v.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? "" : v.substr(a, b - a + 1);
        }
        p += tag.size();
    }
}

// One HTTP/1.1 request over a fresh connection; the body of the answer (chunked
// or not), its status code, and this PC's address on that connection.
inline bool http(const std::string& url, const std::string& method, const std::string& headers,
                 const std::string& body, std::string& out, int& status, std::string* local_ip = nullptr,
                 int ms = 3000)
{
    Url u;
    if (!parse_url(url, u)) return false;
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(u.host.c_str(), std::to_string(u.port).c_str(), &hints, &res) != 0 || !res) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool ok = false;
    if (s != INVALID_SOCKET) {
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        connect(s, res->ai_addr, (int)res->ai_addrlen);
        fd_set w, e;
        FD_ZERO(&w); FD_ZERO(&e); FD_SET(s, &w); FD_SET(s, &e);
        timeval tv{ms / 1000, (ms % 1000) * 1000};
        if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w)) {
            nb = 0;
            ioctlsocket(s, FIONBIO, &nb);
            DWORD t = (DWORD)ms;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof t);
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&t, sizeof t);
            if (local_ip) {
                sockaddr_in me{};
                int n = sizeof me;
                char b[32] = {};
                if (getsockname(s, (sockaddr*)&me, &n) == 0) inet_ntop(AF_INET, &me.sin_addr, b, sizeof b);
                *local_ip = b;
            }
            std::string req = method + " " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) +
                              "\r\nConnection: close\r\n" + headers;
            if (!body.empty() || method == "POST") req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
            req += "\r\n" + body;
            if (send(s, req.data(), (int)req.size(), 0) == (int)req.size()) {
                std::string all;
                char buf[4096];
                int n;
                while ((n = recv(s, buf, sizeof buf, 0)) > 0 && all.size() < (1u << 20)) all.append(buf, n);
                size_t he = all.find("\r\n\r\n");
                if (he != std::string::npos && all.compare(0, 5, "HTTP/") == 0) {
                    status = atoi(all.c_str() + all.find(' ') + 1);
                    std::string head = lower(all.substr(0, he)), rest = all.substr(he + 4);
                    if (head.find("transfer-encoding: chunked") != std::string::npos) {
                        out.clear();
                        size_t p = 0;
                        for (;;) {
                            size_t le = rest.find("\r\n", p);
                            if (le == std::string::npos) break;
                            size_t len = strtoul(rest.substr(p, le - p).c_str(), nullptr, 16);
                            if (len == 0 || le + 2 + len > rest.size()) break;
                            out.append(rest, le + 2, len);
                            p = le + 2 + len + 2;
                        }
                    } else {
                        out = rest;
                    }
                    ok = true;
                }
            }
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    return ok;
}

// The router's description URLs, from SSDP answers (bound to bind_ip, this PC's LAN address).
inline std::vector<std::string> discover(const std::string& bind_ip, int ms = 2500)
{
    std::vector<std::string> found;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return found;
    sockaddr_in me{};
    me.sin_family = AF_INET;
    if (!bind_ip.empty()) inet_pton(AF_INET, bind_ip.c_str(), &me.sin_addr);
    bind(s, (sockaddr*)&me, sizeof me);
    if (!bind_ip.empty()) {   // multicast out of that interface
        in_addr ifc{};
        inet_pton(AF_INET, bind_ip.c_str(), &ifc);
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&ifc, sizeof ifc);
    }
    int ttl = 2;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof ttl);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
    for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                           "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                           "urn:schemas-upnp-org:service:WANIPConnection:1"}) {
        std::string m = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                                    "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
        sendto(s, m.data(), (int)m.size(), 0, (sockaddr*)&to, sizeof to);
    }
    DWORD end = GetTickCount() + (DWORD)ms;
    for (;;) {
        DWORD now = GetTickCount();
        if ((int)(end - now) <= 0) break;
        fd_set r;
        FD_ZERO(&r);
        FD_SET(s, &r);
        DWORD left = end - now;
        timeval tv{(long)(left / 1000), (long)(left % 1000) * 1000};
        if (select(0, &r, nullptr, nullptr, &tv) <= 0) break;
        char buf[2048];
        int n = recv(s, buf, sizeof buf - 1, 0);
        if (n <= 0) continue;
        std::string a(buf, n), la = lower(a);
        size_t p = la.find("\r\nlocation:");
        if (p == std::string::npos) continue;
        p += 11;
        size_t e = a.find("\r\n", p);
        std::string loc = a.substr(p, e == std::string::npos ? std::string::npos : e - p);
        size_t f = loc.find_first_not_of(" \t");
        loc = f == std::string::npos ? "" : loc.substr(f);
        bool seen = false;
        for (auto& l : found) seen |= l == loc;
        if (!loc.empty() && !seen) found.push_back(loc);
    }
    closesocket(s);
    return found;
}

// The WAN connection service in a description, its control URL made absolute.
inline bool read_description(const std::string& location, Gateway& g)
{
    std::string x;
    int status = 0;
    if (!http(location, "GET", "", "", x, status, &g.local_ip) || status != 200) return false;
    Url lu;
    parse_url(location, lu);
    std::string base = xml_value(x, "URLBase");
    if (base.empty()) base = "http://" + lu.host + ":" + std::to_string(lu.port);
    while (!base.empty() && base.back() == '/') base.pop_back();
    for (const char* want : {"urn:schemas-upnp-org:service:WANIPConnection:2",
                             "urn:schemas-upnp-org:service:WANIPConnection:1",
                             "urn:schemas-upnp-org:service:WANPPPConnection:1"}) {
        size_t p = x.find(std::string(want) + "<");
        if (p == std::string::npos) continue;
        std::string ctl = xml_value(x, "controlURL", p);
        if (ctl.empty()) continue;
        g.service = want;
        g.control = ctl.compare(0, 7, "http://") == 0 ? ctl : base + (ctl[0] == '/' ? "" : "/") + ctl;
        return true;
    }
    return false;
}

// A SOAP call; the answer's body. err gets the UPnP error code (or -1) on failure.
inline bool soap(const Gateway& g, const std::string& action, const std::string& args, std::string& out, int& err)
{
    std::string body =
        "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action +
        " xmlns:u=\"" + g.service + "\">" + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
    std::string headers = "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + g.service + "#" + action + "\"\r\n";
    int status = 0;
    err = -1;
    if (!http(g.control, "POST", headers, body, out, status)) return false;
    if (status == 200) return true;
    std::string code = xml_value(out, "errorCode");
    if (!code.empty()) err = atoi(code.c_str());
    return false;
}

// Find the router: the first answer whose description has a WAN connection.
inline bool find_gateway(const std::string& lan_ip, Gateway& g)
{
    for (const auto& loc : discover(lan_ip))
        if (read_description(loc, g)) return true;
    return false;
}

inline std::string external_ip(const Gateway& g)
{
    std::string out;
    int err;
    if (!soap(g, "GetExternalIPAddress", "", out, err)) return "";
    return xml_value(out, "NewExternalIPAddress");
}

// Forward external port to this PC's same port. 0 = done, else the UPnP error
// (718: the port already goes to another PC, 725: only permanent mappings), -1 = no answer.
inline int add(const Gateway& g, int port, const char* proto, const std::string& desc)
{
    for (int lease : {0, 604800}) {   // IGD1 routers want 0 (permanent); some IGD2 ones refuse 0
        std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
                           "</NewExternalPort><NewProtocol>" + proto + "</NewProtocol><NewInternalPort>" +
                           std::to_string(port) + "</NewInternalPort><NewInternalClient>" + g.local_ip +
                           "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>" + desc +
                           "</NewPortMappingDescription><NewLeaseDuration>" + std::to_string(lease) +
                           "</NewLeaseDuration>";
        std::string out;
        int err;
        if (soap(g, "AddPortMapping", args, out, err)) return 0;
        if (err != 725 && err != 724 && err != 402 && err != 501) return err;
    }
    return -1;
}

inline void remove(const Gateway& g, int port, const char* proto)
{
    std::string out;
    int err;
    soap(g, "DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
         "</NewExternalPort><NewProtocol>" + proto + "</NewProtocol>", out, err);
}

}  // namespace upnp
