#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace ts3steam {

enum class SlotId {
    A,
    B,
};

struct SlotState {
    SlotId active = SlotId::A;
    bool pending = false;
    std::string version;
};

struct CoreManifest {
    std::string version;
    int api_version = 0;
    std::string url;
    std::string sha256;
};

struct SelfSlotInfo {
    std::filesystem::path ab_root;
    SlotId current_slot = SlotId::A;
};

/// 返回另一个备用槽位 ID（A <-> B）
SlotId OtherSlot(SlotId slot);

/// 返回槽位短名称 ("a" / "b")
const char* SlotName(SlotId slot);

/// 返回槽位子目录名称 (L"slot_a" / L"slot_b")
const wchar_t* SlotDirName(SlotId slot);

/// 解析 active_slot.ini 文本
SlotState ParseSlotState(std::string_view content);

/// 序列化 active_slot.ini 文本
std::string SerializeSlotState(const SlotState& state);

/// 从磁盘加载槽位状态文件；不存在或读取失败时返回默认状态 (slot A, pending=false)
SlotState LoadSlotStateFile(const std::filesystem::path& path);

/// 通过临时文件 + rename 原子写入二进制数据
bool AtomicWriteBytes(const std::filesystem::path& target, const uint8_t* data, size_t size);

/// 原子保存槽位状态文件
bool SaveSlotStateFileAtomic(const std::filesystem::path& path, const SlotState& state);

/// 比较语义化版本号（支持可选前导 v/V 与 major.minor.patch），返回 -1 / 0 / 1
int CompareSemVer(std::string_view a, std::string_view b);

/// 解析 release/manifest.json；字段缺失、api_version <= 0 或 sha256 非 64 位 hex 时返回 nullopt
std::optional<CoreManifest> ParseCoreManifestJson(std::string_view json);

/// 使用 Windows CNG (bcrypt) 计算内存缓冲区的 SHA-256（小写 64 位 hex）
std::string ComputeSha256Hex(const uint8_t* data, size_t size);

/// 读取文件并计算 SHA-256（小写 64 位 hex），失败返回空串
std::string ComputeFileSha256Hex(const std::filesystem::path& path);

/// 判断当前模块路径是否位于 .../slot_a/core_win64.dll 或 .../slot_b/core_win64.dll
std::optional<SelfSlotInfo> DetectSelfSlot(const std::filesystem::path& module_path);

} // namespace ts3steam
