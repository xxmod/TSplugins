#include "denoiser_manager.hpp"

#include <cstdio>
#include <utility>
#include <vector>

namespace ts3denoise {

DenoiserManager::DenoiserManager(
    std::shared_ptr<IDenoiserFactory> factory,
    std::filesystem::path config_path,
    PluginConfig initial_config)
    : factory_(std::move(factory)),
      config_path_(std::move(config_path)),
      config_(std::move(initial_config)) {
    ClampConfig(config_);
    global_enabled_.store(config_.global_enabled, std::memory_order_relaxed);
    reset_after_silence_ms_.store(config_.reset_after_silence_ms, std::memory_order_relaxed);
    std::atomic_store(&active_snapshot_, std::make_shared<const ActiveSlotMap>());
    std::atomic_store(&capture_snapshot_, std::shared_ptr<ActiveSlot>{});
}

DenoiserManager::~DenoiserManager() {
    ClearAll();
}

void DenoiserManager::SetModelReady() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    model_ready_.store(true, std::memory_order_release);
    RebuildSlotsForAllLocked();
}

bool DenoiserManager::IsModelReady() const {
    return model_ready_.load(std::memory_order_acquire);
}

void DenoiserManager::RegisterOrUpdateClient(
    uint64_t sch_id,
    uint16_t client_id,
    const std::string& uid,
    const std::string& nickname) {
    if (sch_id == 0 || client_id == 0 || uid.empty()) {
        return;
    }
    const ClientKey key{sch_id, client_id};
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto& meta = client_meta_[key];
    const bool uid_changed = (meta.uid != uid);
    meta.uid = uid;
    if (!nickname.empty()) {
        meta.nickname = nickname;
    }

    auto user_it = config_.users.find(uid);
    if (user_it != config_.users.end() && !nickname.empty() && user_it->second.remark != nickname) {
        user_it->second.remark = nickname;
        PersistConfigLocked();
    }

    if (uid_changed) {
        slots_.erase(key);
    }
    SyncSlotForClientLocked(key, uid);
    PublishSnapshotLocked();
}

void DenoiserManager::RemoveClient(uint64_t sch_id, uint16_t client_id) {
    const ClientKey key{sch_id, client_id};
    std::lock_guard<std::mutex> lock(state_mutex_);
    client_meta_.erase(key);
    if (slots_.erase(key) > 0) {
        PublishSnapshotLocked();
    }
}

void DenoiserManager::ClearServer(uint64_t sch_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    for (auto it = client_meta_.begin(); it != client_meta_.end();) {
        if (it->first.sch_id == sch_id) {
            it = client_meta_.erase(it);
        } else {
            ++it;
        }
    }
    bool changed = false;
    for (auto it = slots_.begin(); it != slots_.end();) {
        if (it->first.sch_id == sch_id) {
            it = slots_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) {
        PublishSnapshotLocked();
    }
}

void DenoiserManager::ClearAll() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    client_meta_.clear();
    slots_.clear();
    capture_slot_.reset();
    std::atomic_store(&active_snapshot_, std::make_shared<const ActiveSlotMap>());
    std::atomic_store(&capture_snapshot_, std::shared_ptr<ActiveSlot>{});
}

void DenoiserManager::UpdateSlotTalkStatus(
    const std::shared_ptr<ActiveSlot>& slot,
    bool is_talking,
    uint64_t now_ms) const {
    if (!slot) {
        return;
    }
    if (!is_talking) {
        slot->last_stop_talk_ms.store(now_ms, std::memory_order_relaxed);
    } else {
        const uint64_t last_stop = slot->last_stop_talk_ms.load(std::memory_order_relaxed);
        const uint32_t threshold = reset_after_silence_ms_.load(std::memory_order_relaxed);
        if (last_stop > 0 && now_ms > last_stop && (now_ms - last_stop) >= threshold) {
            slot->pending_reset.store(true, std::memory_order_relaxed);
        }
    }
}

void DenoiserManager::OnClientTalkStatusChanged(
    uint64_t sch_id,
    uint16_t client_id,
    bool is_talking,
    uint64_t now_ms) {
    auto snap = std::atomic_load(&active_snapshot_);
    if (!snap) {
        return;
    }
    auto it = snap->find(ClientKey{sch_id, client_id});
    if (it != snap->end()) {
        UpdateSlotTalkStatus(it->second, is_talking, now_ms);
    }
}

void DenoiserManager::OnSelfTalkStatusChanged(bool is_talking, uint64_t now_ms) {
    auto cap = std::atomic_load(&capture_snapshot_);
    UpdateSlotTalkStatus(cap, is_talking, now_ms);
}

void DenoiserManager::EnsureStereoEnginesIfNeeded() {
    if (!factory_ || !model_ready_.load(std::memory_order_acquire)) {
        return;
    }

    struct PendingStereo {
        std::shared_ptr<ActiveSlot> slot;
        float atten_lim_db = 25.0f;
        float post_filter_beta = 0.0f;
    };
    std::vector<PendingStereo> pending;

    auto collect = [&pending](const std::shared_ptr<ActiveSlot>& slot) {
        if (slot && slot->session && slot->session->NeedsStereoEngine() && !slot->session->HasRightEngine()) {
            pending.push_back(PendingStereo{
                slot,
                slot->atten_lim_db.load(std::memory_order_relaxed),
                slot->post_filter_beta.load(std::memory_order_relaxed),
            });
        }
    };

    if (auto snap = std::atomic_load(&active_snapshot_)) {
        for (const auto& kv : *snap) {
            collect(kv.second);
        }
    }
    collect(std::atomic_load(&capture_snapshot_));

    for (auto& item : pending) {
        auto right_engine = factory_->Create(item.atten_lim_db, item.post_filter_beta);
        if (!right_engine) {
            continue;
        }
        std::lock_guard<std::mutex> audio_lock(item.slot->audio_mutex);
        if (item.slot->session && !item.slot->session->HasRightEngine()) {
            item.slot->session->AttachRightEngine(std::move(right_engine));
        }
    }
}

bool DenoiserManager::ProcessSlotAudio(
    const std::shared_ptr<ActiveSlot>& slot,
    int16_t* samples,
    int sample_count,
    int channels) {
    if (!slot || !slot->enabled.load(std::memory_order_relaxed) || !slot->session) {
        return false;
    }

    std::unique_lock<std::mutex> audio_lock(slot->audio_mutex, std::try_to_lock);
    if (!audio_lock.owns_lock()) {
        return false;
    }

    slot->session->UpdateParams(
        slot->atten_lim_db.load(std::memory_order_relaxed),
        slot->post_filter_beta.load(std::memory_order_relaxed),
        slot->highpass_80hz.load(std::memory_order_relaxed),
        slot->makeup_gain_db.load(std::memory_order_relaxed));

    if (slot->pending_reset.exchange(false, std::memory_order_relaxed)) {
        slot->session->Reset();
    }

    slot->session->Process(samples, sample_count, channels);
    return true;
}

void DenoiserManager::ProcessPlaybackAudio(
    uint64_t sch_id,
    uint16_t client_id,
    int16_t* samples,
    int sample_count,
    int channels) {
    if (!samples || sample_count <= 0) {
        return;
    }
    if (!global_enabled_.load(std::memory_order_relaxed)) {
        return;
    }

    auto snap = std::atomic_load(&active_snapshot_);
    if (!snap || snap->empty()) {
        return;
    }

    auto it = snap->find(ClientKey{sch_id, client_id});
    if (it != snap->end()) {
        ProcessSlotAudio(it->second, samples, sample_count, channels);
    }
}

bool DenoiserManager::ProcessCaptureAudio(
    int16_t* samples,
    int sample_count,
    int channels) {
    if (!samples || sample_count <= 0) {
        return false;
    }
    if (!global_enabled_.load(std::memory_order_relaxed)) {
        return false;
    }
    auto cap = std::atomic_load(&capture_snapshot_);
    return ProcessSlotAudio(cap, samples, sample_count, channels);
}

bool DenoiserManager::ToggleUserEnabled(
    const std::string& uid,
    const std::string& nickname,
    bool* out_enabled,
    std::string* err_msg) {
    if (uid.empty()) {
        if (err_msg) {
            *err_msg = "UID 为空";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = config_.users.find(uid);
    if (it == config_.users.end()) {
        UserDenoiseRule rule = MakeDefaultRule(config_, nickname);
        rule.enabled = true;
        config_.users[uid] = rule;
        if (out_enabled) {
            *out_enabled = true;
        }
    } else {
        it->second.enabled = !it->second.enabled;
        if (!nickname.empty()) {
            it->second.remark = nickname;
        }
        if (out_enabled) {
            *out_enabled = it->second.enabled;
        }
    }
    PersistConfigLocked();
    RebuildSlotsForAllLocked(err_msg);
    return true;
}

bool DenoiserManager::SetUserAttenLim(
    const std::string& uid,
    const std::string& nickname,
    float atten_lim_db,
    std::string* err_msg) {
    if (uid.empty()) {
        if (err_msg) {
            *err_msg = "UID 为空";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = config_.users.find(uid);
    if (it == config_.users.end()) {
        UserDenoiseRule rule = MakeDefaultRule(config_, nickname);
        rule.enabled = true;
        rule.atten_lim_db = atten_lim_db;
        ClampRule(rule);
        config_.users[uid] = rule;
    } else {
        it->second.enabled = true;
        it->second.atten_lim_db = atten_lim_db;
        if (!nickname.empty()) {
            it->second.remark = nickname;
        }
        ClampRule(it->second);
    }
    PersistConfigLocked();
    RebuildSlotsForAllLocked(err_msg);
    return true;
}

bool DenoiserManager::ToggleUserHighpass(
    const std::string& uid,
    const std::string& nickname,
    bool* out_highpass,
    std::string* err_msg) {
    if (uid.empty()) {
        if (err_msg) {
            *err_msg = "UID 为空";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = config_.users.find(uid);
    if (it == config_.users.end()) {
        UserDenoiseRule rule = MakeDefaultRule(config_, nickname);
        rule.enabled = true;
        rule.highpass_80hz = !rule.highpass_80hz;
        config_.users[uid] = rule;
        if (out_highpass) {
            *out_highpass = rule.highpass_80hz;
        }
    } else {
        it->second.highpass_80hz = !it->second.highpass_80hz;
        if (!nickname.empty()) {
            it->second.remark = nickname;
        }
        if (out_highpass) {
            *out_highpass = it->second.highpass_80hz;
        }
    }
    PersistConfigLocked();
    RebuildSlotsForAllLocked(err_msg);
    return true;
}

bool DenoiserManager::RemoveUserRule(const std::string& uid, bool* out_existed) {
    if (uid.empty()) {
        if (out_existed) {
            *out_existed = false;
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    const size_t erased = config_.users.erase(uid);
    if (out_existed) {
        *out_existed = (erased > 0);
    }
    if (erased > 0) {
        PersistConfigLocked();
        RebuildSlotsForAllLocked();
    }
    return true;
}

bool DenoiserManager::ToggleCaptureEnabled(bool* out_enabled, std::string* err_msg) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    config_.capture.enabled = !config_.capture.enabled;
    if (out_enabled) {
        *out_enabled = config_.capture.enabled;
    }
    PersistConfigLocked();
    SyncCaptureSlotLocked(err_msg);
    PublishSnapshotLocked();
    return true;
}

bool DenoiserManager::SetCaptureAttenLim(float atten_lim_db, std::string* err_msg) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    config_.capture.enabled = true;
    config_.capture.atten_lim_db = atten_lim_db;
    ClampRule(config_.capture);
    PersistConfigLocked();
    SyncCaptureSlotLocked(err_msg);
    PublishSnapshotLocked();
    return true;
}

bool DenoiserManager::ToggleCaptureHighpass(bool* out_highpass, std::string* err_msg) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    config_.capture.highpass_80hz = !config_.capture.highpass_80hz;
    if (out_highpass) {
        *out_highpass = config_.capture.highpass_80hz;
    }
    PersistConfigLocked();
    SyncCaptureSlotLocked(err_msg);
    PublishSnapshotLocked();
    return true;
}

bool DenoiserManager::ToggleGlobalEnabled(bool* out_enabled) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    config_.global_enabled = !config_.global_enabled;
    global_enabled_.store(config_.global_enabled, std::memory_order_relaxed);
    if (out_enabled) {
        *out_enabled = config_.global_enabled;
    }
    PersistConfigLocked();
    return config_.global_enabled;
}

void DenoiserManager::ReloadConfig(PluginConfig new_cfg) {
    ClampConfig(new_cfg);
    std::lock_guard<std::mutex> lock(state_mutex_);
    config_ = std::move(new_cfg);
    global_enabled_.store(config_.global_enabled, std::memory_order_relaxed);
    reset_after_silence_ms_.store(config_.reset_after_silence_ms, std::memory_order_relaxed);
    RebuildSlotsForAllLocked();
}

PluginConfig DenoiserManager::GetConfigCopy() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return config_;
}

std::optional<std::string> DenoiserManager::GetClientUid(uint64_t sch_id, uint16_t client_id) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = client_meta_.find(ClientKey{sch_id, client_id});
    if (it == client_meta_.end() || it->second.uid.empty()) {
        return std::nullopt;
    }
    return it->second.uid;
}

std::string DenoiserManager::FormatRuleInfoBBCodeLocked(const UserDenoiseRule* rule, bool is_capture) const {
    if (!model_ready_.load(std::memory_order_acquire)) {
        return "[color=#d9822b]AI 模型预热中...[/color]";
    }
    if (!rule) {
        return config_.global_enabled
                   ? "[color=#888888]未开启（右键用户可开启）[/color]"
                   : "[color=#888888]未开启（插件已全局暂停）[/color]";
    }
    if (!config_.global_enabled) {
        return is_capture
                   ? "[color=#d9822b]麦克风降噪已配置但全局已暂停[/color]"
                   : "[color=#d9822b]已配置但全局已暂停[/color]";
    }
    if (!rule->enabled) {
        return is_capture
                   ? "[color=#888888]麦克风输入降噪未开启[/color]"
                   : "[color=#888888]已暂停（规则已保留）[/color]";
    }
    char buf[256]{};
    std::snprintf(
        buf,
        sizeof(buf),
        "[color=#2e9e44]%s[/color] | DeepFilterNet3 | %s | 80Hz低切:%s",
        is_capture ? "麦克风输入降噪已开启" : "已开启",
        StrengthLabel(rule->atten_lim_db).c_str(),
        rule->highpass_80hz ? "开" : "关");
    return std::string(buf);
}

std::string DenoiserManager::FormatClientInfoBBCode(const std::string& uid) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = config_.users.find(uid);
    const UserDenoiseRule* rule = (it != config_.users.end()) ? &it->second : nullptr;
    return FormatRuleInfoBBCodeLocked(rule, false);
}

std::string DenoiserManager::FormatSelfInfoBBCode() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return FormatRuleInfoBBCodeLocked(&config_.capture, true);
}

size_t DenoiserManager::ActiveSlotCount() const {
    auto snap = std::atomic_load(&active_snapshot_);
    return snap ? snap->size() : 0;
}

bool DenoiserManager::IsCaptureSlotActive() const {
    auto cap = std::atomic_load(&capture_snapshot_);
    return cap != nullptr && cap->enabled.load(std::memory_order_relaxed);
}

void DenoiserManager::ApplyRuleToSlot(ActiveSlot& slot, const UserDenoiseRule& rule) {
    slot.enabled.store(rule.enabled, std::memory_order_relaxed);
    slot.atten_lim_db.store(rule.atten_lim_db, std::memory_order_relaxed);
    slot.post_filter_beta.store(rule.post_filter_beta, std::memory_order_relaxed);
    slot.highpass_80hz.store(rule.highpass_80hz, std::memory_order_relaxed);
    slot.makeup_gain_db.store(rule.makeup_gain_db, std::memory_order_relaxed);
}

std::shared_ptr<DenoiserManager::ActiveSlot> DenoiserManager::CreateSlotForRule(
    const std::string& uid,
    const UserDenoiseRule& rule,
    std::string* err_msg) {
    if (!factory_) {
        return nullptr;
    }
    auto left = factory_->Create(rule.atten_lim_db, rule.post_filter_beta, err_msg);
    if (!left) {
        return nullptr;
    }
    auto slot = std::make_shared<ActiveSlot>();
    slot->uid = uid;
    ApplyRuleToSlot(*slot, rule);
    slot->session = std::make_unique<PerClientAudioSession>(
        std::move(left),
        nullptr,
        rule.atten_lim_db,
        rule.post_filter_beta,
        rule.highpass_80hz,
        rule.makeup_gain_db);
    return slot;
}

void DenoiserManager::SyncSlotForClientLocked(
    const ClientKey& key,
    const std::string& uid,
    std::string* err_msg) {
    auto user_it = config_.users.find(uid);
    if (user_it == config_.users.end() || !user_it->second.enabled) {
        slots_.erase(key);
        return;
    }
    if (!model_ready_.load(std::memory_order_acquire)) {
        return;
    }
    const auto& rule = user_it->second;
    auto slot_it = slots_.find(key);
    if (slot_it != slots_.end() && slot_it->second && slot_it->second->uid == uid) {
        ApplyRuleToSlot(*slot_it->second, rule);
        return;
    }
    auto new_slot = CreateSlotForRule(uid, rule, err_msg);
    if (new_slot) {
        slots_[key] = std::move(new_slot);
    }
}

void DenoiserManager::SyncCaptureSlotLocked(std::string* err_msg) {
    if (!config_.capture.enabled) {
        capture_slot_.reset();
        return;
    }
    if (!model_ready_.load(std::memory_order_acquire)) {
        return;
    }
    if (capture_slot_) {
        ApplyRuleToSlot(*capture_slot_, config_.capture);
        return;
    }
    auto new_slot = CreateSlotForRule("__capture__", config_.capture, err_msg);
    if (new_slot) {
        capture_slot_ = std::move(new_slot);
    }
}

void DenoiserManager::RebuildSlotsForAllLocked(std::string* err_msg) {
    for (auto it = slots_.begin(); it != slots_.end();) {
        auto meta_it = client_meta_.find(it->first);
        if (meta_it == client_meta_.end()) {
            it = slots_.erase(it);
            continue;
        }
        auto user_it = config_.users.find(meta_it->second.uid);
        if (user_it == config_.users.end() || !user_it->second.enabled) {
            it = slots_.erase(it);
            continue;
        }
        ++it;
    }

    for (const auto& kv : client_meta_) {
        SyncSlotForClientLocked(kv.first, kv.second.uid, err_msg);
    }
    SyncCaptureSlotLocked(err_msg);
    PublishSnapshotLocked();
}

void DenoiserManager::PublishSnapshotLocked() {
    auto snap = std::make_shared<ActiveSlotMap>(slots_);
    std::atomic_store(&active_snapshot_, std::shared_ptr<const ActiveSlotMap>(snap));
    std::atomic_store(&capture_snapshot_, capture_slot_);
}

void DenoiserManager::PersistConfigLocked() const {
    if (!config_path_.empty()) {
        SaveConfigAtomic(config_path_, config_);
    }
}

} // namespace ts3denoise
