#include "phone-hub.h"
#include "h264-decoder.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <media-io/video-io.h>
#include <chrono>
#include <cstring>
#include <sstream>
#include <algorithm>

namespace {
constexpr uint32_t PACKET_MAGIC = 0x504F4253; // "POBS"
constexpr uint16_t TCP_STREAM_PORT = 8766;
constexpr uint16_t UDP_DISCOVERY_PORT = 8767;
constexpr uint16_t HTTP_PANEL_PORT = 8765;

enum PacketType : uint8_t {
    PKT_HELLO = 1,
    PKT_VIDEO_H264 = 2,
    PKT_AUDIO_PCM = 3,
    PKT_CONTROL_JSON = 4,
    PKT_PING = 5
};

uint32_t ReadBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint64_t ReadBE64(const uint8_t* p) {
    return (uint64_t(ReadBE32(p)) << 32) | uint64_t(ReadBE32(p + 4));
}

void WriteBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

bool RecvExact(SOCKET s, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, reinterpret_cast<char*>(buf + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool SendAll(SOCKET s, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, reinterpret_cast<const char*>(buf + sent), static_cast<int>(len - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::string ExtractJsonString(const std::string& json, const std::string& key, const std::string& fallback = "") {
    std::string pattern = "\"" + key + "\"";
    auto pos = json.find(pattern);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return fallback;
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return fallback;
    auto end = json.find('"', pos + 1);
    if (end == std::string::npos) return fallback;
    return json.substr(pos + 1, end - pos - 1);
}

uint32_t ExtractJsonUint(const std::string& json, const std::string& key, uint32_t fallback = 0) {
    std::string pattern = "\"" + key + "\"";
    auto pos = json.find(pattern);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return fallback;
    try {
        return static_cast<uint32_t>(std::stoul(json.substr(pos + 1)));
    } catch (...) {
        return fallback;
    }
}

uint64_t NowNs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}
} // namespace

struct PhoneHub::ClientSession {
    SOCKET sock = INVALID_SOCKET;
    std::mutex sendMutex;
    std::string id;
    std::string name;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps = 30;
    std::atomic<bool> active{ true };
};

PhoneHub& PhoneHub::Instance() {
    static PhoneHub instance;
    return instance;
}

void PhoneHub::Start() {
    if (running_.exchange(true)) return;

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    acceptThread_ = std::thread(&PhoneHub::TcpAcceptLoop, this);
    udpThread_ = std::thread(&PhoneHub::UdpBroadcastLoop, this);
    httpThread_ = std::thread(&PhoneHub::HttpServerLoop, this);
}

void PhoneHub::Stop() {
    if (!running_.exchange(false)) return;

    if (listenSock_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(listenSock_));
        listenSock_ = ~uintptr_t(0);
    }
    if (httpSock_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(httpSock_));
        httpSock_ = ~uintptr_t(0);
    }

    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (auto& kv : clients_) {
            kv.second->active = false;
            if (kv.second->sock != INVALID_SOCKET) {
                closesocket(kv.second->sock);
                kv.second->sock = INVALID_SOCKET;
            }
        }
        clients_.clear();
        subscriptions_.clear();
    }

    if (acceptThread_.joinable()) acceptThread_.join();
    if (udpThread_.joinable()) udpThread_.join();
    if (httpThread_.joinable()) httpThread_.join();

    WSACleanup();
}

void PhoneHub::RegisterSource(obs_source_t* source, const std::string& targetPhoneId, bool mirror) {
    std::lock_guard<std::mutex> lk(mutex_);
    subscriptions_.push_back({ source, targetPhoneId, mirror });
}

void PhoneHub::UpdateSource(obs_source_t* source, const std::string& targetPhoneId, bool mirror) {
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& sub : subscriptions_) {
        if (sub.source == source) {
            sub.targetPhoneId = targetPhoneId;
            sub.mirror = mirror;
            return;
        }
    }
    subscriptions_.push_back({ source, targetPhoneId, mirror });
}

void PhoneHub::UnregisterSource(obs_source_t* source) {
    std::lock_guard<std::mutex> lk(mutex_);
    subscriptions_.erase(
        std::remove_if(subscriptions_.begin(), subscriptions_.end(),
            [source](const PhoneSubscription& s) { return s.source == source; }),
        subscriptions_.end()
    );
}

std::vector<PhoneSummary> PhoneHub::GetConnectedPhones() {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<PhoneSummary> list;
    list.reserve(clients_.size());
    for (const auto& kv : clients_) {
        PhoneSummary item;
        item.id = kv.second->id;
        item.name = kv.second->name;
        item.width = kv.second->width;
        item.height = kv.second->height;
        item.fps = kv.second->fps;
        item.connected = kv.second->active.load();
        list.push_back(item);
    }
    return list;
}

bool PhoneHub::SendControlCommand(const std::string& targetPhoneId, const std::string& jsonPayload) {
    std::shared_ptr<ClientSession> target;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        std::string resolved = ResolveTargetPhoneIdLocked(targetPhoneId);
        auto it = clients_.find(resolved);
        if (it != clients_.end()) {
            target = it->second;
        }
    }
    if (!target || !target->active || target->sock == INVALID_SOCKET) return false;

    std::vector<uint8_t> pkt(9 + jsonPayload.size());
    WriteBE32(pkt.data(), PACKET_MAGIC);
    pkt[4] = PKT_CONTROL_JSON;
    WriteBE32(pkt.data() + 5, static_cast<uint32_t>(jsonPayload.size()));
    std::memcpy(pkt.data() + 9, jsonPayload.data(), jsonPayload.size());

    std::lock_guard<std::mutex> slk(target->sendMutex);
    return SendAll(target->sock, pkt.data(), pkt.size());
}

std::string PhoneHub::ResolveTargetPhoneIdLocked(const std::string& requestedId) const {
    if (!requestedId.empty() && requestedId != "auto") {
        if (clients_.find(requestedId) != clients_.end()) return requestedId;
        return "";
    }
    if (!clients_.empty()) {
        return clients_.begin()->first;
    }
    return "";
}

void PhoneHub::DispatchVideoFrame(const std::string& phoneId, uint32_t width, uint32_t height, uint32_t stride,
                                  const uint8_t* yPlane, const uint8_t* uvPlane, uint64_t timestampNs) {
    std::vector<obs_source_t*> targets;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& sub : subscriptions_) {
            if (ResolveTargetPhoneIdLocked(sub.targetPhoneId) == phoneId) {
                targets.push_back(sub.source);
            }
        }
    }
    if (targets.empty()) return;

    obs_source_frame frame{};
    frame.format = VIDEO_FORMAT_NV12;
    frame.width = width;
    frame.height = height;
    frame.data[0] = const_cast<uint8_t*>(yPlane);
    frame.linesize[0] = stride;
    frame.data[1] = const_cast<uint8_t*>(uvPlane);
    frame.linesize[1] = stride;
    frame.timestamp = timestampNs;
    frame.full_range = false;
    video_format_get_parameters_for_format(
        VIDEO_CS_709, VIDEO_RANGE_PARTIAL, VIDEO_FORMAT_NV12,
        frame.color_matrix, frame.color_range_min, frame.color_range_max
    );

    for (obs_source_t* src : targets) {
        obs_source_output_video(src, &frame);
    }
}

void PhoneHub::DispatchAudioFrame(const std::string& phoneId, const uint8_t* pcmData, size_t pcmBytes, uint64_t timestampNs) {
    if (pcmBytes < 2) return;
    std::vector<obs_source_t*> targets;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& sub : subscriptions_) {
            if (ResolveTargetPhoneIdLocked(sub.targetPhoneId) == phoneId) {
                targets.push_back(sub.source);
            }
        }
    }
    if (targets.empty()) return;

    obs_source_audio audio{};
    audio.samples_per_sec = 48000;
    audio.speakers = SPEAKERS_MONO;
    audio.format = AUDIO_FORMAT_16BIT;
    audio.frames = static_cast<uint32_t>(pcmBytes / 2);
    audio.data[0] = pcmData;
    audio.timestamp = timestampNs;

    for (obs_source_t* src : targets) {
        obs_source_output_audio(src, &audio);
    }
}

void PhoneHub::TcpAcceptLoop() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return;

    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(TCP_STREAM_PORT);

    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(s, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(s);
        return;
    }

    listenSock_ = static_cast<uintptr_t>(s);

    while (running_) {
        SOCKET client = accept(s, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (!running_) break;
            continue;
        }
        int nodelay = 1;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        std::thread(&PhoneHub::HandleClient, this, static_cast<uintptr_t>(client)).detach();
    }
}

void PhoneHub::HandleClient(uintptr_t rawSock) {
    SOCKET s = static_cast<SOCKET>(rawSock);
    auto session = std::make_shared<ClientSession>();
    session->sock = s;

    H264Decoder decoder;
    bool decoderReady = decoder.Init();
    blog(LOG_INFO, "[phone-obs-cam] H264Decoder Init: %s", decoderReady ? "OK" : "FAILED");

    std::string registeredId;
    uint64_t decodedCount = 0;
    uint8_t header[9];
    std::vector<uint8_t> payload;

    while (running_ && session->active) {
        if (!RecvExact(s, header, 9)) break;

        uint32_t magic = ReadBE32(header);
        if (magic != PACKET_MAGIC) break;

        uint8_t type = header[4];
        uint32_t len = ReadBE32(header + 5);
        if (len > 8 * 1024 * 1024) break;

        payload.resize(len);
        if (len > 0 && !RecvExact(s, payload.data(), len)) break;

        if (type == PKT_HELLO) {
            std::string json(reinterpret_cast<const char*>(payload.data()), payload.size());
            std::string pid = ExtractJsonString(json, "phoneId", "phone-" + std::to_string(rawSock));
            std::string pname = ExtractJsonString(json, "name", "Android Phone");
            uint32_t w = ExtractJsonUint(json, "width", 1920);
            uint32_t h = ExtractJsonUint(json, "height", 1080);
            uint32_t fps = ExtractJsonUint(json, "fps", 30);

            session->id = pid;
            session->name = pname;
            session->width = w;
            session->height = h;
            session->fps = fps;
            registeredId = pid;

            std::lock_guard<std::mutex> lk(mutex_);
            auto oldIt = clients_.find(pid);
            if (oldIt != clients_.end() && oldIt->second != session) {
                oldIt->second->active = false;
                if (oldIt->second->sock != INVALID_SOCKET) {
                    closesocket(oldIt->second->sock);
                    oldIt->second->sock = INVALID_SOCKET;
                }
            }
            clients_[pid] = session;
            blog(LOG_INFO, "[phone-obs-cam] Phone connected: %s (%s)", pname.c_str(), pid.c_str());
        } else if (type == PKT_VIDEO_H264 && decoderReady && !registeredId.empty() && payload.size() > 8) {
            uint64_t tsUs = ReadBE64(payload.data());
            const uint8_t* h264Data = payload.data() + 8;
            size_t h264Size = payload.size() - 8;
            uint64_t obsTs = NowNs();

            decoder.Decode(h264Data, h264Size, tsUs, [&](const DecodedFrame& f) {
                if (decodedCount == 0) {
                    blog(LOG_INFO, "[phone-obs-cam] First decoded frame from %s: %ux%u (stride=%u)",
                         registeredId.c_str(), f.width, f.height, f.stride);
                }
                decodedCount++;
                session->width = f.width;
                session->height = f.height;
                DispatchVideoFrame(registeredId, f.width, f.height, f.stride, f.yPlane, f.uvPlane, obsTs);
            });
        } else if (type == PKT_AUDIO_PCM && !registeredId.empty() && payload.size() > 8) {
            const uint8_t* pcmData = payload.data() + 8;
            size_t pcmBytes = payload.size() - 8;
            DispatchAudioFrame(registeredId, pcmData, pcmBytes, NowNs());
        } else if (type == PKT_PING) {
            uint8_t pong[9];
            WriteBE32(pong, PACKET_MAGIC);
            pong[4] = PKT_PING;
            WriteBE32(pong + 5, 0);
            std::lock_guard<std::mutex> slk(session->sendMutex);
            SendAll(s, pong, 9);
        }
    }

    decoder.Shutdown();
    closesocket(s);

    if (!registeredId.empty()) {
        std::lock_guard<std::mutex> lk(mutex_);
        auto it = clients_.find(registeredId);
        if (it != clients_.end() && it->second == session) {
            clients_.erase(it);
            blog(LOG_INFO, "[phone-obs-cam] Phone disconnected: %s", session->name.c_str());
        }
    }
}

void PhoneHub::UdpBroadcastLoop() {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;

    BOOL bcast = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));

    char hostName[128] = "OBS-PC";
    DWORD hostLen = sizeof(hostName);
    GetComputerNameA(hostName, &hostLen);

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(UDP_DISCOVERY_PORT);
    dst.sin_addr.s_addr = INADDR_BROADCAST;

    while (running_) {
        std::string ip = GetPrimaryLocalIp();
        std::string msg = "PHONE_OBS_CAM|" + std::string(hostName) + "|" + ip + "|" + std::to_string(TCP_STREAM_PORT);
        sendto(s, msg.data(), static_cast<int>(msg.size()), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));

        for (int i = 0; i < 15 && running_; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    closesocket(s);
}

std::string PhoneHub::GetPrimaryLocalIp() {
    ULONG bufLen = 15000;
    std::vector<uint8_t> buf(bufLen);
    IP_ADAPTER_ADDRESSES* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                             nullptr, addrs, &bufLen) != NO_ERROR) {
        return "127.0.0.1";
    }

    std::string bestIp = "127.0.0.1";
    int bestScore = -999;

    for (IP_ADAPTER_ADDRESSES* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            sockaddr_in* sa = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
            if (!sa || sa->sin_family != AF_INET) continue;
            char ipStr[INET_ADDRSTRLEN]{};
            inet_ntop(AF_INET, &sa->sin_addr, ipStr, sizeof(ipStr));
            std::string ip(ipStr);
            int score = 0;
            if (a->IfType == IF_TYPE_IEEE80211) score += 30;
            else if (a->IfType == IF_TYPE_ETHERNET_CSMACD) score += 20;
            if (ip.rfind("192.168.", 0) == 0) score += 10;
            else if (ip.rfind("10.", 0) == 0) score += 5;

            if (score > bestScore) {
                bestScore = score;
                bestIp = ip;
            }
        }
    }
    return bestIp;
}

void PhoneHub::HttpServerLoop() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return;

    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(HTTP_PANEL_PORT);

    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(s, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(s);
        return;
    }
    httpSock_ = static_cast<uintptr_t>(s);

    while (running_) {
        SOCKET client = accept(s, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (!running_) break;
            continue;
        }
        std::thread(&PhoneHub::HandleHttpClient, this, static_cast<uintptr_t>(client)).detach();
    }
}

void PhoneHub::HandleHttpClient(uintptr_t rawSock) {
    SOCKET s = static_cast<SOCKET>(rawSock);
    char reqBuf[4096];
    int n = recv(s, reqBuf, sizeof(reqBuf) - 1, 0);
    if (n <= 0) {
        closesocket(s);
        return;
    }
    reqBuf[n] = '\0';
    std::string req(reqBuf);

    std::string body;
    std::string contentType = "text/html; charset=utf-8";

    if (req.rfind("GET /api/phones", 0) == 0) {
        contentType = "application/json; charset=utf-8";
        auto phones = GetConnectedPhones();
        std::ostringstream oss;
        oss << "{\"ip\":\"" << GetPrimaryLocalIp() << "\",\"port\":" << TCP_STREAM_PORT << ",\"phones\":[";
        for (size_t i = 0; i < phones.size(); ++i) {
            if (i > 0) oss << ",";
            oss << "{\"id\":\"" << phones[i].id << "\",\"name\":\"" << phones[i].name
                << "\",\"width\":" << phones[i].width << ",\"height\":" << phones[i].height
                << ",\"fps\":" << phones[i].fps << "}";
        }
        oss << "]}";
        body = oss.str();
    } else if (req.rfind("POST /api/control", 0) == 0) {
        contentType = "application/json; charset=utf-8";
        auto pos = req.find("\r\n\r\n");
        std::string payload = (pos != std::string::npos) ? req.substr(pos + 4) : "";
        std::string pid = ExtractJsonString(payload, "phoneId", "auto");
        bool ok = SendControlCommand(pid, payload);
        body = ok ? "{\"ok\":true}" : "{\"ok\":false}";
    } else {
        std::string ip = GetPrimaryLocalIp();
        body =
            "<!DOCTYPE html><html lang='fa' dir='rtl'><head><meta charset='UTF-8'>"
            "<title>Phone OBS Cam - پنل کنترل</title>"
            "<style>body{font-family:Tahoma,sans-serif;background:#0b1120;color:#f8fafc;padding:24px;max-width:960px;margin:0 auto}"
            ".card{background:#111827;border:1px solid #1f2937;border-radius:14px;padding:18px;margin-bottom:16px}"
            "button{background:#2563eb;color:#fff;border:0;padding:8px 14px;border-radius:8px;cursor:pointer;margin:4px}"
            "code{background:#020617;padding:4px 8px;border-radius:6px;color:#6ee7b7;direction:ltr;display:inline-block}</style></head><body>"
            "<h2>📷 پنل مرکزی پلاگین Phone OBS Cam</h2>"
            "<div class='card'>آدرس اتصال مستقیم در شبکه محلی: <code>" + ip + ":8766</code><br><br>"
            "گوشی‌های متصل در شبکه محلی به صورت خودکار این کامپیوتر را پیدا می‌کنند.</div>"
            "<div id='list'>در حال بارگذاری...</div>"
            "<script>"
            "async function cmd(phoneId, action, value){await fetch('/api/control',{method:'POST',body:JSON.stringify({phoneId,action,value})});}"
            "async function refresh(){const r=await fetch('/api/phones');const d=await r.json();"
            "const el=document.getElementById('list');"
            "if(!d.phones.length){el.innerHTML='<div class=card>هنوز گوشی متصل نشده است.</div>';return;}"
            "el.innerHTML=d.phones.map(p=>`<div class=card><b>${p.name}</b> (${p.width}x${p.height})<br><br>"
            "<button onclick=\"cmd('${p.id}','switch_camera',true)\">🔄 تغییر دوربین</button>"
            "<button onclick=\"cmd('${p.id}','toggle_torch',true)\">🔦 فلاش</button>"
            "<button onclick=\"cmd('${p.id}','toggle_mic',true)\">🎙️ میکروفون</button>"
            "<button onclick=\"cmd('${p.id}','toggle_dim',true)\">🌙 تیره کردن صفحه</button>"
            "<button onclick=\"cmd('${p.id}','set_resolution','720p')\">720p</button>"
            "<button onclick=\"cmd('${p.id}','set_resolution','1080p')\">1080p</button>"
            "</div>`).join('');}"
            "refresh();setInterval(refresh,2500);"
            "</script></body></html>";
    }

    std::ostringstream resp;
    resp << "HTTP/1.1 200 OK\r\n"
         << "Content-Type: " << contentType << "\r\n"
         << "Content-Length: " << body.size() << "\r\n"
         << "Connection: close\r\n\r\n"
         << body;

    std::string full = resp.str();
    SendAll(s, reinterpret_cast<const uint8_t*>(full.data()), full.size());
    closesocket(s);
}
