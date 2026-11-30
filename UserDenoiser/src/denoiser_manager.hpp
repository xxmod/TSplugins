#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "audio_session.hpp"
#include "config.hpp"
#include "denoiser_engine.hpp"

namespace ts3denoise {

struct ClientKey {
    uint64_t sch_id = 0;
    uint16_t client_id = 0;

    bool operator==(const ClientKey& other) const {
        return sch_id == other.sch_id && client_id == other.client_id;
    }
};

struct ClientKeyHash {
    size_t operator()(const ClientKey& k) const noexcept {
        const size_t h1 = std::hash<uint64_t>{}(k.sch_id);
        const size_t h2 = std::hash<uint16_t>{}(k.client_id);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
};

class DenoiserManager {
public:
    DenoiserManager(
        std::shared_ptr<IDenoiserFactory> factory,
        std::filesystem::path config_path,
        PluginConfig initial_config);

    ~DenoiserManager();

    DenoiserManager(const DenoiserManager&) = delete;
    DenoiserManager& operator=(const DenoiserManager&) = delete;

    void SetModelReady();
    bool IsModelReady() const;

    void RegisterOrUpdateClient(
        uint64_t sch_id,
        uint16_t client_id,
        const std::string& uid,
        const std::string& nickname);

    void RemoveClient(uint64_t sch_id, uint16_t client_id);
    void ClearServer(uint64_t sch_id);
    void ClearAll();

    void OnClientTalkStatusChanged(
        uint64_t sch_id,
        uint16_t client_id,
        bool is_talking,
        uint64_t now_ms);

    void OnSelfTalkStatusChanged(bool is_talking, uint64_t now_ms);

    void EnsureStereoEnginesIfNeeded();

    void ProcessPlaybackAudio(
        uint64_t sch_id,
        uint16_t client_id,
        int16_t* samples,
        int sample_count,
        int channels);

    bool ProcessCaptureAudio(
        int16_t* samples,
        int sample_count,
        int channels);

    bool ToggleUserEnabled(
        const std::string& uid,
        const std::string& nickname,
        bool* out_enabled = nullptr,
        std::string* err_msg = nullptr);

    bool SetUserAttenLim(
        const std::string& uid,
        const std::string& nickname,
        float atten_lim_db,
        std::string* err_msg = nullptr);

    bool ToggleUserHighpass(
        const std::string& uid,
        const std::string& nickname,
        bool* out_highpass = nullptr,
        std::string* err_msg = nullptr);

    bool RemoveUserRule(const std::string& uid, bool* out_existed = nullptr);

    bool ToggleCaptureEnabled(bool* out_enabled = nullptr, std::string* err_msg = nullptr);
    bool SetCaptureAttenLim(float atten_lim_db, std::string* err_msg = nullptr);
    bool ToggleCaptureHighpass(bool* out_highpass = nullptr, std::string* err_msg = nullptr);

    bool ToggleGlobalEnabled(bool* out_enabled = nullptr);
    void ReloadConfig(PluginConfig new_cfg);

    PluginConfig GetConfigCopy() const;
    std::optional<std::string> GetClientUid(uint64_t sch_id, uint16_t client_id) const;
    std::string FormatClientInfoBBCode(const std::string& uid) const;
    std::string FormatSelfInfoBBCode() const;

    size_t ActiveSlotCount() const;
    bool IsCaptureSlotActive() const;

private:
    struct ClientMeta {
        std::string uid;
        std::string nickname;
    };

    struct ActiveSlot {
        std::string uid;
        std::atomic<bool> enabled{true};
        std::atomic<float> atten_lim_db{25.0f};
        std::atomic<float> post_filter_beta{0.0f};
        std::atomic<bool> highpass_80hz{true};
        std::atomic<float> makeup_gain_db{0.0f};
        std::atomic<bool> pending_reset{false};
        std::atomic<uint64_t> last_stop_talk_ms{0};
        std::mutex audio_mutex;
        std::unique_ptr<PerClientAudioSession> session;
    };

    using ActiveSlotMap = std::unordered_map<ClientKey, std::shared_ptr<ActiveSlot>, ClientKeyHash>;

    void RebuildSlotsForAllLocked(std::string* err_msg = nullptr);
    void SyncSlotForClientLocked(const ClientKey& key, const std::string& uid, std::string* err_msg = nullptr);
    void SyncCaptureSlotLocked(std::string* err_msg = nullptr);
    void PublishSnapshotLocked();
    void PersistConfigLocked() const;
    std::shared_ptr<ActiveSlot> CreateSlotForRule(const std::string& uid, const UserDenoiseRule& rule, std::string* err_msg);
    static void ApplyRuleToSlot(ActiveSlot& slot, const UserDenoiseRule& rule);
    void UpdateSlotTalkStatus(const std::shared_ptr<ActiveSlot>& slot, bool is_talking, uint64_t now_ms) const;
    static bool ProcessSlotAudio(
        const std::shared_ptr<ActiveSlot>& slot,
        int16_t* samples,
        int sample_count,
        int channels);
    std::string FormatRuleInfoBBCodeLocked(const UserDenoiseRule* rule, bool is_capture) const;

    std::shared_ptr<IDenoiserFactory> factory_;
    std::filesystem::path config_path_;

    mutable std::mutex state_mutex_;
    PluginConfig config_;
    std::unordered_map<ClientKey, ClientMeta, ClientKeyHash> client_meta_;
    ActiveSlotMap slots_;
    std::shared_ptr<ActiveSlot> capture_slot_;

    std::shared_ptr<const ActiveSlotMap> active_snapshot_;
    std::shared_ptr<ActiveSlot> capture_snapshot_;
    std::atomic<bool> model_ready_{false};
    std::atomic<bool> global_enabled_{true};
    std::atomic<uint32_t> reset_after_silence_ms_{1500};
};

} // namespace ts3denoise
