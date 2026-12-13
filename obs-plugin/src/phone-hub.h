#pragma once

#include <obs-module.h>
#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <thread>
#include <unordered_map>

struct PhoneSummary {
    std::string id;
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 0;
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
    bool connected = false;
};

struct PhoneSubscription {
    obs_source_t* source = nullptr;
    std::string targetPhoneId; // empty or "auto" = first connected phone
    bool mirror = false;
};

class PhoneHub {
public:
    static PhoneHub& Instance();

    void Start();
    void Stop();

    void RegisterSource(obs_source_t* source, const std::string& targetPhoneId, bool mirror);
    void UpdateSource(obs_source_t* source, const std::string& targetPhoneId, bool mirror);
    void UnregisterSource(obs_source_t* source);

    std::vector<PhoneSummary> GetConnectedPhones();
    bool SendControlCommand(const std::string& targetPhoneId, const std::string& jsonPayload);

private:
    PhoneHub() = default;
    ~PhoneHub() = default;

    struct ClientSession;

    void TcpAcceptLoop();
    void UdpBroadcastLoop();
    void HttpServerLoop();
    void HandleClient(uintptr_t sock);
    void HandleHttpClient(uintptr_t sock);

    void DispatchVideoFrame(const std::string& phoneId, uint32_t width, uint32_t height, uint32_t stride,
                            const uint8_t* yPlane, const uint8_t* uvPlane, uint64_t timestampNs);
    void DispatchAudioFrame(const std::string& phoneId, const uint8_t* pcmData, size_t pcmBytes, uint64_t timestampNs);
    void InitStandbyFrame();
    void SendStandbyToSource(obs_source_t* source);
    void BroadcastStandbyForDisconnected();

    std::string ResolveTargetPhoneIdLocked(const std::string& requestedId) const;
    std::string GetPrimaryLocalIp();

    std::atomic<bool> running_{ false };
    uintptr_t listenSock_ = ~uintptr_t(0);
    uintptr_t httpSock_ = ~uintptr_t(0);

    std::thread acceptThread_;
    std::thread udpThread_;
    std::thread httpThread_;

    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<ClientSession>> clients_;
    std::vector<PhoneSubscription> subscriptions_;
    std::vector<uint8_t> standbyBgra_;
    uint32_t standbyW_ = 1280;
    uint32_t standbyH_ = 720;
};
