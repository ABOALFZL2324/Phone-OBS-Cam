#include "phone-hub.h"
#include "h264-decoder.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <media-io/video-io.h>
#include <util/platform.h>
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
    PKT_PING = 5,
    PKT_STATE_UPDATE = 6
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

int ExtractJsonInt(const std::string& json, const std::string& key, int fallback = 0) {
    std::string pattern = "\"" + key + "\"";
    auto pos = json.find(pattern);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return fallback;
    try {
        return std::stoi(json.substr(pos + 1));
    } catch (...) {
        return fallback;
    }
}

double ExtractJsonDouble(const std::string& json, const std::string& key, double fallback = 0.0) {
    std::string pattern = "\"" + key + "\"";
    auto pos = json.find(pattern);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return fallback;
    try {
        return std::stod(json.substr(pos + 1));
    } catch (...) {
        return fallback;
    }
}

bool ExtractJsonBool(const std::string& json, const std::string& key, bool fallback = false) {
    std::string pattern = "\"" + key + "\"";
    auto pos = json.find(pattern);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return fallback;
    auto sub = json.substr(pos + 1, 12);
    if (sub.find("true") != std::string::npos) return true;
    if (sub.find("false") != std::string::npos) return false;
    return fallback;
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out;
}

uint64_t NowNs() {
    return os_gettime_ns();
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
    std::string resolution = "1080p";
    std::string facing = "back";
    bool torch = false;
    bool mic = true;
    double zoom = 1.0;
    double maxZoom = 4.0;
    int exposure = 0;
    int minExposure = -4;
    int maxExposure = 4;
    bool dim = false;
    uint64_t nextAudioTs = 0;
    std::atomic<bool> active{ true };
};

PhoneHub& PhoneHub::Instance() {
    static PhoneHub instance;
    return instance;
}

void PhoneHub::Start() {
    if (running_.exchange(true)) return;

    InitStandbyFrame();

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
    bool hasPhone = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        subscriptions_.push_back({ source, targetPhoneId, mirror });
        hasPhone = !ResolveTargetPhoneIdLocked(targetPhoneId).empty();
    }
    if (!hasPhone) {
        SendStandbyToSource(source);
    }
}

void PhoneHub::UpdateSource(obs_source_t* source, const std::string& targetPhoneId, bool mirror) {
    bool hasPhone = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        bool found = false;
        for (auto& sub : subscriptions_) {
            if (sub.source == source) {
                sub.targetPhoneId = targetPhoneId;
                sub.mirror = mirror;
                found = true;
                break;
            }
        }
        if (!found) {
            subscriptions_.push_back({ source, targetPhoneId, mirror });
        }
        hasPhone = !ResolveTargetPhoneIdLocked(targetPhoneId).empty();
    }
    if (!hasPhone) {
        SendStandbyToSource(source);
    }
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
        item.resolution = kv.second->resolution;
        item.facing = kv.second->facing;
        item.torch = kv.second->torch;
        item.mic = kv.second->mic;
        item.zoom = kv.second->zoom;
        item.maxZoom = kv.second->maxZoom;
        item.exposure = kv.second->exposure;
        item.minExposure = kv.second->minExposure;
        item.maxExposure = kv.second->maxExposure;
        item.dim = kv.second->dim;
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

void PhoneHub::InitStandbyFrame() {
    const int w = static_cast<int>(standbyW_);
    const int h = static_cast<int>(standbyH_);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);

    if (dib && bits) {
        HGDIOBJ oldBmp = SelectObject(memDc, dib);

        // Dark studio background (#0B1120)
        HBRUSH bgBrush = CreateSolidBrush(RGB(11, 17, 32));
        RECT fullRect{ 0, 0, w, h };
        FillRect(memDc, &fullRect, bgBrush);
        DeleteObject(bgBrush);

        // Centered rounded card (#131C31) with subtle border (#334155)
        HBRUSH cardBrush = CreateSolidBrush(RGB(19, 28, 49));
        HPEN borderPen = CreatePen(PS_SOLID, 2, RGB(51, 65, 85));
        HGDIOBJ oldBrush = SelectObject(memDc, cardBrush);
        HGDIOBJ oldPen = SelectObject(memDc, borderPen);
        RoundRect(memDc, 240, 170, w - 240, h - 170, 28, 28);
        SelectObject(memDc, oldBrush);
        SelectObject(memDc, oldPen);
        DeleteObject(cardBrush);
        DeleteObject(borderPen);

        // Subtle status dot (amber/slate)
        HBRUSH dotBrush = CreateSolidBrush(RGB(245, 158, 11));
        HPEN dotPen = CreatePen(PS_SOLID, 1, RGB(245, 158, 11));
        oldBrush = SelectObject(memDc, dotBrush);
        oldPen = SelectObject(memDc, dotPen);
        Ellipse(memDc, w / 2 - 12, 225, w / 2 + 12, 249);
        SelectObject(memDc, oldBrush);
        SelectObject(memDc, oldPen);
        DeleteObject(dotBrush);
        DeleteObject(dotPen);

        SetBkMode(memDc, TRANSPARENT);

        HFONT titleFont = CreateFontW(46, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HFONT subFont = CreateFontW(26, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HFONT brandFont = CreateFontW(20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        HGDIOBJ oldFont = SelectObject(memDc, titleFont);
        SetTextColor(memDc, RGB(241, 245, 249));
        RECT r1{ 260, 275, w - 260, 340 };
        DrawTextW(memDc, L"CAMERA STANDBY", -1, &r1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDc, subFont);
        SetTextColor(memDc, RGB(148, 163, 184));
        RECT r2{ 260, 345, w - 260, 400 };
        DrawTextW(memDc, L"No Signal  —  Waiting for Camera Connection", -1, &r2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDc, brandFont);
        SetTextColor(memDc, RGB(96, 165, 250));
        RECT r3{ 260, 445, w - 260, 495 };
        DrawTextW(memDc, L"Phone OBS Cam", -1, &r3, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDc, oldFont);
        DeleteObject(titleFont);
        DeleteObject(subFont);
        DeleteObject(brandFont);

        standbyBgra_.resize(static_cast<size_t>(w) * h * 4);
        std::memcpy(standbyBgra_.data(), bits, standbyBgra_.size());

        SelectObject(memDc, oldBmp);
        DeleteObject(dib);
    }
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
}

void PhoneHub::SendStandbyToSource(obs_source_t* source) {
    if (!source || standbyBgra_.empty()) return;
    obs_source_frame frame{};
    frame.format = VIDEO_FORMAT_BGRX;
    frame.width = standbyW_;
    frame.height = standbyH_;
    frame.data[0] = standbyBgra_.data();
    frame.linesize[0] = standbyW_ * 4;
    frame.timestamp = NowNs();
    frame.full_range = true;
    obs_source_output_video(source, &frame);
}

void PhoneHub::BroadcastStandbyForDisconnected() {
    std::vector<obs_source_t*> disconnectedSources;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& sub : subscriptions_) {
            if (ResolveTargetPhoneIdLocked(sub.targetPhoneId).empty()) {
                disconnectedSources.push_back(sub.source);
            }
        }
    }
    for (obs_source_t* src : disconnectedSources) {
        SendStandbyToSource(src);
    }
}

void PhoneHub::DispatchVideoFrame(const std::string& phoneId, uint32_t width, uint32_t height, uint32_t stride,
                                  const uint8_t* yPlane, const uint8_t* uvPlane, uint64_t timestampNs) {
    std::vector<obs_source_t*> normalTargets;
    std::vector<obs_source_t*> mirrorTargets;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& sub : subscriptions_) {
            if (ResolveTargetPhoneIdLocked(sub.targetPhoneId) == phoneId) {
                if (sub.mirror) mirrorTargets.push_back(sub.source);
                else normalTargets.push_back(sub.source);
            }
        }
    }
    if (normalTargets.empty() && mirrorTargets.empty()) return;

    obs_source_frame frame{};
    frame.format = VIDEO_FORMAT_NV12;
    frame.width = width;
    frame.height = height;
    frame.timestamp = timestampNs;
    frame.full_range = false;
    video_format_get_parameters_for_format(
        VIDEO_CS_709, VIDEO_RANGE_PARTIAL, VIDEO_FORMAT_NV12,
        frame.color_matrix, frame.color_range_min, frame.color_range_max
    );

    if (!normalTargets.empty()) {
        frame.data[0] = const_cast<uint8_t*>(yPlane);
        frame.linesize[0] = stride;
        frame.data[1] = const_cast<uint8_t*>(uvPlane);
        frame.linesize[1] = stride;
        for (obs_source_t* src : normalTargets) {
            obs_source_output_video(src, &frame);
        }
    }

    if (!mirrorTargets.empty()) {
        std::vector<uint8_t> mY(static_cast<size_t>(width) * height);
        std::vector<uint8_t> mUV(static_cast<size_t>(width) * (height / 2));
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* srcRow = yPlane + static_cast<size_t>(y) * stride;
            uint8_t* dstRow = mY.data() + static_cast<size_t>(y) * width;
            for (uint32_t x = 0; x < width; ++x) {
                dstRow[x] = srcRow[width - 1 - x];
            }
        }
        uint32_t uvH = height / 2;
        uint32_t halfW = width / 2;
        for (uint32_t y = 0; y < uvH; ++y) {
            const uint8_t* srcRow = uvPlane + static_cast<size_t>(y) * stride;
            uint8_t* dstRow = mUV.data() + static_cast<size_t>(y) * width;
            for (uint32_t x = 0; x < halfW; ++x) {
                uint32_t sx = (halfW - 1 - x) * 2;
                dstRow[x * 2] = srcRow[sx];
                dstRow[x * 2 + 1] = srcRow[sx + 1];
            }
        }
        frame.data[0] = mY.data();
        frame.linesize[0] = width;
        frame.data[1] = mUV.data();
        frame.linesize[1] = width;
        for (obs_source_t* src : mirrorTargets) {
            obs_source_output_video(src, &frame);
        }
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
            uint64_t now = NowNs();
            uint64_t frames = static_cast<uint64_t>(pcmBytes / 2);
            if (session->nextAudioTs == 0 || now > session->nextAudioTs + 120000000ULL ||
                session->nextAudioTs > now + 120000000ULL) {
                session->nextAudioTs = now;
            }
            DispatchAudioFrame(registeredId, pcmData, pcmBytes, session->nextAudioTs);
            session->nextAudioTs += (frames * 1000000000ULL) / 48000ULL;
        } else if (type == PKT_STATE_UPDATE && !registeredId.empty()) {
            std::string json(reinterpret_cast<const char*>(payload.data()), payload.size());
            std::lock_guard<std::mutex> lk(mutex_);
            session->width = ExtractJsonUint(json, "width", session->width);
            session->height = ExtractJsonUint(json, "height", session->height);
            session->fps = ExtractJsonUint(json, "fps", session->fps);
            session->resolution = ExtractJsonString(json, "resolution", session->resolution);
            session->facing = ExtractJsonString(json, "facing", session->facing);
            session->torch = ExtractJsonBool(json, "torch", session->torch);
            session->mic = ExtractJsonBool(json, "mic", session->mic);
            session->zoom = ExtractJsonDouble(json, "zoom", session->zoom);
            session->maxZoom = ExtractJsonDouble(json, "maxZoom", session->maxZoom);
            session->exposure = ExtractJsonInt(json, "exposure", session->exposure);
            session->minExposure = ExtractJsonInt(json, "minExposure", session->minExposure);
            session->maxExposure = ExtractJsonInt(json, "maxExposure", session->maxExposure);
            session->dim = ExtractJsonBool(json, "dim", session->dim);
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
        bool removed = false;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            auto it = clients_.find(registeredId);
            if (it != clients_.end() && it->second == session) {
                clients_.erase(it);
                removed = true;
                blog(LOG_INFO, "[phone-obs-cam] Phone disconnected: %s", session->name.c_str());
            }
        }
        if (removed) {
            BroadcastStandbyForDisconnected();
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
    std::string req;
    char tmp[4096];
    size_t headerEnd = std::string::npos;
    size_t contentLen = 0;

    while (req.size() < 65536) {
        int n = recv(s, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        req.append(tmp, static_cast<size_t>(n));
        if (headerEnd == std::string::npos) {
            headerEnd = req.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                std::string lowerHdr = req.substr(0, headerEnd);
                std::transform(lowerHdr.begin(), lowerHdr.end(), lowerHdr.begin(), ::tolower);
                auto clPos = lowerHdr.find("content-length:");
                if (clPos != std::string::npos) {
                    try {
                        contentLen = std::stoul(lowerHdr.substr(clPos + 15));
                    } catch (...) {
                        contentLen = 0;
                    }
                }
            }
        }
        if (headerEnd != std::string::npos && req.size() >= headerEnd + 4 + contentLen) {
            break;
        }
    }
    if (req.empty()) {
        closesocket(s);
        return;
    }

    std::string body;
    std::string contentType = "text/html; charset=utf-8";

    if (req.rfind("GET /api/phones", 0) == 0) {
        contentType = "application/json; charset=utf-8";
        auto phones = GetConnectedPhones();
        std::ostringstream oss;
        oss << "{\"ip\":\"" << GetPrimaryLocalIp() << "\",\"port\":" << TCP_STREAM_PORT << ",\"phones\":[";
        for (size_t i = 0; i < phones.size(); ++i) {
            if (i > 0) oss << ",";
            oss << "{\"id\":\"" << EscapeJson(phones[i].id) << "\",\"name\":\"" << EscapeJson(phones[i].name)
                << "\",\"width\":" << phones[i].width << ",\"height\":" << phones[i].height
                << ",\"fps\":" << phones[i].fps
                << ",\"resolution\":\"" << EscapeJson(phones[i].resolution) << "\""
                << ",\"facing\":\"" << EscapeJson(phones[i].facing) << "\""
                << ",\"torch\":" << (phones[i].torch ? "true" : "false")
                << ",\"mic\":" << (phones[i].mic ? "true" : "false")
                << ",\"zoom\":" << phones[i].zoom
                << ",\"maxZoom\":" << phones[i].maxZoom
                << ",\"exposure\":" << phones[i].exposure
                << ",\"minExposure\":" << phones[i].minExposure
                << ",\"maxExposure\":" << phones[i].maxExposure
                << ",\"dim\":" << (phones[i].dim ? "true" : "false")
                << "}";
        }
        oss << "]}";
        body = oss.str();
    } else if (req.rfind("POST /api/control", 0) == 0) {
        contentType = "application/json; charset=utf-8";
        std::string payload = (headerEnd != std::string::npos) ? req.substr(headerEnd + 4, contentLen) : "";
        std::string pid = ExtractJsonString(payload, "phoneId", "auto");
        bool ok = SendControlCommand(pid, payload);
        body = ok ? "{\"ok\":true}" : "{\"ok\":false}";
    } else if (req.rfind("GET /dock", 0) == 0) {
        body = R"HTML(<!DOCTYPE html>
<html lang="fa" dir="rtl">
<head>
<meta charset="UTF-8" />
<title>Phone OBS Cam Quick Dock</title>
<style>
  * { box-sizing:border-box; margin:0; padding:0; }
  body { font-family:Tahoma,"Segoe UI",sans-serif; background:#1e2028; color:#f8fafc; padding:10px; font-size:12px; }
  .row { display:flex; align-items:center; flex-wrap:wrap; gap:6px; margin-bottom:8px; }
  select { flex:1; min-width:130px; background:#111318; color:#f8fafc; border:1px solid #334155; border-radius:6px; padding:5px 8px; font-family:inherit; font-size:12px; }
  button { background:#2b2f3a; color:#e2e8f0; border:1px solid #3f4654; border-radius:6px; padding:6px 10px; font-family:inherit; font-size:12px; cursor:pointer; transition:0.12s; }
  button:hover { background:#3b4252; }
  button.on { background:#10b981; border-color:#10b981; color:#022c22; font-weight:700; }
  .badge { background:#111318; border:1px solid #334155; padding:5px 8px; border-radius:6px; color:#6ee7b7; direction:ltr; font-family:Consolas,monospace; }
  .empty { color:#94a3b8; text-align:center; padding:8px; }
</style>
</head>
<body>
  <div class="row">
    <select id="phoneSel" onchange="renderActive()"></select>
    <span id="zoomBadge" class="badge">1.0x</span>
  </div>
  <div id="controls" class="row">
    <button onclick="send('zoom_in',true)">🔍+ زوم</button>
    <button onclick="send('zoom_out',true)">🔍- زوم</button>
    <button id="bTorch" onclick="send('toggle_torch',true)">🔦 فلاش</button>
    <button onclick="send('auto_focus',true)">🎯 فوکوس</button>
    <button id="bFlip" onclick="send('switch_camera',true)">🔄 دوربین</button>
    <button id="bMic" onclick="send('toggle_mic',true)">🎙️ صدا</button>
    <button id="bDim" onclick="send('toggle_dim',true)">🌙 تیره</button>
  </div>
  <div id="msg" class="empty" style="display:none">گوشی متصل نیست</div>
<script>
let phones = [];
function getTarget(){
  const sel = document.getElementById('phoneSel');
  return sel.value || 'auto';
}
async function send(action, value){
  await fetch('/api/control', {
    method:'POST',
    body: JSON.stringify({phoneId: getTarget(), action, value})
  });
  setTimeout(poll, 180);
}
function renderActive(){
  const sel = document.getElementById('phoneSel');
  const p = phones.find(x => x.id === sel.value) || phones[0];
  const msg = document.getElementById('msg');
  const ctrl = document.getElementById('controls');
  if(!p){ msg.style.display='block'; ctrl.style.opacity='0.4'; return; }
  msg.style.display='none'; ctrl.style.opacity='1';
  document.getElementById('zoomBadge').textContent = Number(p.zoom).toFixed(1) + 'x';
  document.getElementById('bTorch').className = p.torch ? 'on' : '';
  document.getElementById('bMic').className = p.mic ? 'on' : '';
  document.getElementById('bMic').textContent = p.mic ? '🎙️ صدا: روشن' : '🔇 صدا: قطع';
  document.getElementById('bDim').className = p.dim ? 'on' : '';
  document.getElementById('bFlip').textContent = p.facing === 'front' ? '🔄 جلو' : '🔄 عقب';
}
async function poll(){
  try {
    const r = await fetch('/api/phones', {cache:'no-store'});
    const d = await r.json();
    phones = d.phones || [];
    const sel = document.getElementById('phoneSel');
    const prev = sel.value;
    sel.innerHTML = phones.length
      ? phones.map(p => `<option value="${p.id}">${p.name} (${p.resolution})</option>`).join('')
      : '<option value="">بدون گوشی</option>';
    if(prev && phones.some(x => x.id === prev)) sel.value = prev;
    renderActive();
  } catch {}
}
poll();
setInterval(poll, 1000);
</script>
</body>
</html>)HTML";
    } else {
        std::string ip = GetPrimaryLocalIp();
        body = R"HTML(<!DOCTYPE html>
<html lang="fa" dir="rtl">
<head>
<meta charset="UTF-8" />
<meta name="viewport" content="width=device-width, initial-scale=1.0" />
<title>Phone OBS Cam - پنل کنترل مرکزی</title>
<style>
  :root { --bg:#0b1120; --card:#111827; --border:#1f2937; --text:#f8fafc; --muted:#94a3b8; --blue:#3b82f6; --green:#10b981; }
  * { box-sizing:border-box; margin:0; padding:0; }
  body { font-family:Tahoma,"Segoe UI",sans-serif; background:var(--bg); color:var(--text); padding:24px; max-width:1100px; margin:0 auto; }
  .top { display:flex; align-items:center; justify-content:space-between; flex-wrap:wrap; gap:12px; margin-bottom:20px; }
  .top h1 { font-size:20px; display:flex; align-items:center; gap:10px; }
  .pill { background:#1e293b; border:1px solid #334155; padding:8px 14px; border-radius:999px; font-size:13px; display:flex; align-items:center; gap:10px; }
  .pill code { color:#6ee7b7; font-family:Consolas,monospace; direction:ltr; font-size:13px; }
  .grid { display:grid; grid-template-columns:repeat(auto-fit, minmax(340px, 1fr)); gap:16px; }
  .card { background:var(--card); border:1px solid var(--border); border-radius:16px; padding:18px; }
  .card-head { display:flex; align-items:center; justify-content:space-between; margin-bottom:14px; padding-bottom:12px; border-bottom:1px solid var(--border); }
  .phone-name { font-size:16px; font-weight:700; display:flex; align-items:center; gap:8px; }
  .dot { width:9px; height:9px; border-radius:50%; background:var(--green); display:inline-block; }
  .specs { font-size:12px; color:#93c5fd; background:rgba(59,130,246,0.12); padding:4px 10px; border-radius:999px; direction:ltr; }
  .sec-label { font-size:12px; color:var(--muted); margin:10px 0 6px; }
  .btn-row { display:grid; grid-template-columns:repeat(3,1fr); gap:8px; }
  .btn-row-2 { display:grid; grid-template-columns:repeat(2,1fr); gap:8px; }
  button { background:#1e293b; color:var(--text); border:1px solid #334155; padding:9px 10px; border-radius:10px; font-family:inherit; font-size:12px; cursor:pointer; transition:0.15s; }
  button:hover { background:#334155; }
  button.primary { background:var(--blue); border-color:var(--blue); font-weight:700; }
  button.active { background:var(--green); border-color:var(--green); color:#022c22; font-weight:700; }
  button.copy-btn { padding:5px 10px; font-size:11px; background:var(--blue); border-color:var(--blue); }
  .empty { text-align:center; padding:42px 20px; color:var(--muted); line-height:1.9; }
  .guide { margin-top:20px; font-size:12px; color:var(--muted); line-height:1.9; }
  .toast { position:fixed; bottom:20px; left:20px; background:var(--green); color:#022c22; padding:10px 16px; border-radius:10px; font-weight:700; font-size:13px; opacity:0; transition:0.2s; pointer-events:none; }
  .toast.show { opacity:1; }
  a { color:#60a5fa; text-decoration:none; }
</style>
</head>
<body>
  <div class="top">
    <h1>📷 پنل کنترل مرکزی Phone OBS Cam</h1>
    <div class="pill">
      <span>آدرس داک سریع OBS:</span>
      <code id="dockCode">http://127.0.0.1:8765/dock</code>
      <button class="copy-btn" onclick="copyText('dockCode','آدرس داک کپی شد!')">کپی</button>
    </div>
    <div class="pill">
      <span>آدرس اتصال شبکه:</span>
      <code id="addrCode">)HTML" + ip + R"HTML(:8766</code>
      <button class="copy-btn" onclick="copyText('addrCode','آدرس شبکه کپی شد!')">کپی</button>
    </div>
  </div>

  <div id="phonesGrid" class="grid">
    <div class="card empty">در حال بررسی گوشی‌های متصل...</div>
  </div>

  <div class="card guide">
    <strong>راهنمای سریع استفاده همزمان از چند گوشی در OBS:</strong><br/>
    ۱. در گوشی‌ها برنامه <strong>Phone OBS Cam</strong> را باز کنید (کامپیوتر به صورت خودکار روی Wi-Fi پیدا می‌شود، یا آدرس بالا را وارد کنید).<br/>
    ۲. در <strong>OBS Studio</strong> به تعداد گوشی‌هایتان سورس <strong>Phone OBS Cam</strong> اضافه کنید و در Properties هر سورس، گوشی مربوطه را انتخاب کنید.<br/>
    ۳. هر گوشی کانال صدای مجزا در <strong>Audio Mixer</strong> خود OBS دارد. | سازنده: <a href="https://www.mehraani.ir" target="_blank">mehraani.ir</a>
  </div>

  <div id="toast" class="toast">انجام شد!</div>

<script>
let draggingId = null;
let lastIdsKey = '';

function showToast(txt){
  const t = document.getElementById('toast');
  t.textContent = txt;
  t.classList.add('show');
  setTimeout(()=>t.classList.remove('show'), 1400);
}
function copyText(elId, msg){
  navigator.clipboard.writeText(document.getElementById(elId).textContent);
  showToast(msg);
}
async function cmd(phoneId, action, value, label){
  const r = await fetch('/api/control', {
    method:'POST',
    body: JSON.stringify({phoneId, action, value})
  });
  const d = await r.json();
  showToast(d.ok ? ('انجام شد: ' + label) : 'گوشی متصل نیست');
  setTimeout(refresh, 200);
}
function buildCard(p){
  return `
    <div class="card" id="card-${p.id}">
      <div class="card-head">
        <div class="phone-name"><span class="dot"></span> <span id="nm-${p.id}"></span></div>
        <div class="specs" id="sp-${p.id}"></div>
      </div>

      <div class="sec-label">دوربین و نور</div>
      <div class="btn-row">
        <button id="cam-${p.id}" onclick="cmd('${p.id}','switch_camera',true,'تغییر دوربین')">🔄 جلو/عقب</button>
        <button id="tr-${p.id}" onclick="cmd('${p.id}','toggle_torch',true,'فلاش')">🔦 فلاش</button>
        <button onclick="cmd('${p.id}','auto_focus',true,'فوکوس خودکار')">🎯 فوکوس</button>
      </div>

      <div class="sec-label">زوم (Zoom): <span id="zv-${p.id}">1.0x</span></div>
      <div style="display:flex;gap:8px;align-items:center;margin-bottom:6px">
        <button onclick="cmd('${p.id}','zoom_out',true,'زوم -')">🔍-</button>
        <input id="zr-${p.id}" type="range" min="1" max="4" step="0.1" value="1" style="flex:1;accent-color:#3b82f6"
               onmousedown="draggingId='${p.id}'" onmouseup="draggingId=null" ontouchstart="draggingId='${p.id}'" ontouchend="draggingId=null"
               oninput="document.getElementById('zv-${p.id}').textContent=Number(this.value).toFixed(1)+'x'"
               onchange="draggingId=null;cmd('${p.id}','set_zoom',Number(this.value),'زوم ' + Number(this.value).toFixed(1)+'x')" />
        <button onclick="cmd('${p.id}','zoom_in',true,'زوم +')">🔍+</button>
      </div>

      <div class="sec-label">روشنایی (Exposure): <span id="ev-${p.id}">0</span></div>
      <input id="er-${p.id}" type="range" min="-4" max="4" step="1" value="0" style="width:100%;accent-color:#3b82f6;margin-bottom:6px"
             onmousedown="draggingId='${p.id}'" onmouseup="draggingId=null" ontouchstart="draggingId='${p.id}'" ontouchend="draggingId=null"
             oninput="document.getElementById('ev-${p.id}').textContent=this.value"
             onchange="draggingId=null;cmd('${p.id}','set_exposure',Number(this.value),'روشنایی ' + this.value)" />

      <div class="sec-label">کیفیت تصویر</div>
      <div class="btn-row">
        <button id="r480-${p.id}" onclick="cmd('${p.id}','set_resolution','480p','480p')">480p</button>
        <button id="r720-${p.id}" onclick="cmd('${p.id}','set_resolution','720p','720p')">720p</button>
        <button id="r1080-${p.id}" onclick="cmd('${p.id}','set_resolution','1080p','1080p')">1080p</button>
      </div>

      <div class="sec-label">فریم‌ریت</div>
      <div class="btn-row">
        <button id="f24-${p.id}" onclick="cmd('${p.id}','set_fps',24,'24 fps')">24 fps</button>
        <button id="f30-${p.id}" onclick="cmd('${p.id}','set_fps',30,'30 fps')">30 fps</button>
        <button id="f60-${p.id}" onclick="cmd('${p.id}','set_fps',60,'60 fps')">60 fps</button>
      </div>

      <div class="sec-label">صدا و صفحه گوشی</div>
      <div class="btn-row-2">
        <button id="mc-${p.id}" onclick="cmd('${p.id}','toggle_mic',true,'میکروفون')">🎙️ صدا</button>
        <button id="dm-${p.id}" onclick="cmd('${p.id}','toggle_dim',true,'تیره کردن صفحه')">🌙 تیره کردن صفحه</button>
      </div>
    </div>`;
}
function updateCard(p){
  document.getElementById('nm-' + p.id).textContent = p.name;
  document.getElementById('sp-' + p.id).textContent = `${p.width}x${p.height} • ${p.fps}fps`;
  document.getElementById('cam-' + p.id).textContent = p.facing === 'front' ? '🔄 دوربین: جلو' : '🔄 دوربین: عقب';
  const tr = document.getElementById('tr-' + p.id);
  tr.classList.toggle('active', !!p.torch);
  tr.textContent = p.torch ? '🔦 فلاش: روشن' : '🔦 فلاش: خاموش';
  const mc = document.getElementById('mc-' + p.id);
  mc.classList.toggle('active', !!p.mic);
  mc.textContent = p.mic ? '🎙️ صدا: روشن' : '🔇 صدا: قطع';
  const dm = document.getElementById('dm-' + p.id);
  dm.classList.toggle('active', !!p.dim);

  ['480p','720p','1080p'].forEach(r => {
    document.getElementById('r' + r.replace('p','') + '-' + p.id).classList.toggle('active', p.resolution === r);
  });
  [24,30,60].forEach(f => {
    document.getElementById('f' + f + '-' + p.id).classList.toggle('active', Number(p.fps) === f);
  });

  if(draggingId !== p.id){
    const zr = document.getElementById('zr-' + p.id);
    zr.max = Number(p.maxZoom || 4).toFixed(1);
    zr.value = Number(p.zoom || 1).toFixed(1);
    document.getElementById('zv-' + p.id).textContent = Number(p.zoom || 1).toFixed(1) + 'x';
    const er = document.getElementById('er-' + p.id);
    er.min = p.minExposure ?? -4;
    er.max = p.maxExposure ?? 4;
    er.value = p.exposure ?? 0;
    document.getElementById('ev-' + p.id).textContent = p.exposure ?? 0;
  }
}
async function refresh(){
  try {
    const r = await fetch('/api/phones', {cache:'no-store'});
    const d = await r.json();
    document.getElementById('addrCode').textContent = d.ip + ':' + d.port;
    const grid = document.getElementById('phonesGrid');
    const list = d.phones || [];
    const idsKey = list.map(p => p.id).join(',');
    if(!list.length){
      lastIdsKey = '';
      grid.innerHTML = '<div class="card empty">هنوز هیچ گوشی متصل نشده است.<br/>برنامه <strong>Phone OBS Cam</strong> را روی گوشی باز کرده و دکمه اتصال را بزنید.</div>';
      return;
    }
    if(idsKey !== lastIdsKey){
      lastIdsKey = idsKey;
      grid.innerHTML = list.map(buildCard).join('');
    }
    list.forEach(updateCard);
  } catch {}
}
refresh();
setInterval(refresh, 1000);
</script>
</body>
</html>)HTML";
    }

    std::ostringstream resp;
    resp << "HTTP/1.1 200 OK\r\n"
         << "Content-Type: " << contentType << "\r\n"
         << "Cache-Control: no-store, no-cache, must-revalidate\r\n"
         << "Content-Length: " << body.size() << "\r\n"
         << "Connection: close\r\n\r\n"
         << body;

    std::string full = resp.str();
    SendAll(s, reinterpret_cast<const uint8_t*>(full.data()), full.size());
    closesocket(s);
}
