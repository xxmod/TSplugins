#include "steam_appinfo.hpp"

#include <cctype>
#include <cstring>
#include <fstream>
#include <string_view>
#include <vector>

namespace ts3steam {

namespace {

constexpr uint32_t kMagicV27 = 0x07564427u;
constexpr uint32_t kMagicV28 = 0x07564428u;
constexpr uint32_t kMagicV29 = 0x07564429u;
constexpr int kMaxKvDepth = 32;
constexpr size_t kMaxAppInfoFileBytes = 256u * 1024u * 1024u;

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

class BinaryReader {
public:
    BinaryReader(const uint8_t* data, size_t pos, size_t end)
        : data_(data), pos_(pos), end_(end) {}

    size_t Pos() const { return pos_; }
    size_t Remaining() const { return pos_ <= end_ ? (end_ - pos_) : 0; }

    bool ReadByte(uint8_t& out) {
        if (Remaining() < 1) {
            return false;
        }
        out = data_[pos_++];
        return true;
    }

    bool ReadUint32(uint32_t& out) {
        if (Remaining() < 4) {
            return false;
        }
        std::memcpy(&out, data_ + pos_, 4);
        pos_ += 4;
        return true;
    }

    bool ReadUint64(uint64_t& out) {
        if (Remaining() < 8) {
            return false;
        }
        std::memcpy(&out, data_ + pos_, 8);
        pos_ += 8;
        return true;
    }

    bool Skip(size_t count) {
        if (count > Remaining()) {
            return false;
        }
        pos_ += count;
        return true;
    }

    bool ReadCString(std::string_view& out) {
        const size_t start = pos_;
        while (pos_ < end_) {
            if (data_[pos_] == 0) {
                out = std::string_view(
                    reinterpret_cast<const char*>(data_ + start), pos_ - start);
                ++pos_;
                return true;
            }
            ++pos_;
        }
        return false;
    }

    bool SkipUtf16CString() {
        while (Remaining() >= 2) {
            const uint8_t b0 = data_[pos_];
            const uint8_t b1 = data_[pos_ + 1];
            pos_ += 2;
            if (b0 == 0 && b1 == 0) {
                return true;
            }
        }
        return false;
    }

private:
    const uint8_t* data_;
    size_t pos_;
    size_t end_;
};

enum class KvStage {
    Root,          // 期待 "appinfo"
    InAppInfo,     // 期待 "common"
    InCommon,      // 期待 "name_localized"
    InNameLocal,   // 收集 "schinese" / "tchinese"
    Other          // 跳过无关子树
};

struct LocalizedResult {
    std::string schinese;
    std::string tchinese;
};

bool ParseBinaryKvNode(
    BinaryReader& reader,
    const std::vector<std::string_view>* string_table,
    KvStage stage,
    int depth,
    LocalizedResult& result) {
    if (depth > kMaxKvDepth) {
        return false;
    }

    while (true) {
        uint8_t type = 0;
        if (!reader.ReadByte(type)) {
            return false;
        }
        if (type == 8) {
            return true;
        }

        std::string_view key;
        if (string_table != nullptr) {
            uint32_t idx = 0;
            if (!reader.ReadUint32(idx) || idx >= string_table->size()) {
                return false;
            }
            key = (*string_table)[idx];
        } else {
            if (!reader.ReadCString(key)) {
                return false;
            }
        }

        switch (type) {
            case 0: {
                KvStage child_stage = KvStage::Other;
                if (stage == KvStage::Root && EqualsIgnoreCaseAscii(key, "appinfo")) {
                    child_stage = KvStage::InAppInfo;
                } else if (stage == KvStage::InAppInfo && EqualsIgnoreCaseAscii(key, "common")) {
                    child_stage = KvStage::InCommon;
                } else if (stage == KvStage::InCommon && EqualsIgnoreCaseAscii(key, "name_localized")) {
                    child_stage = KvStage::InNameLocal;
                }
                if (!ParseBinaryKvNode(reader, string_table, child_stage, depth + 1, result)) {
                    return false;
                }
                break;
            }
            case 1: {
                std::string_view val;
                if (!reader.ReadCString(val)) {
                    return false;
                }
                if (stage == KvStage::InNameLocal && !val.empty()) {
                    if (EqualsIgnoreCaseAscii(key, "schinese")) {
                        result.schinese = std::string(val);
                    } else if (EqualsIgnoreCaseAscii(key, "tchinese")) {
                        result.tchinese = std::string(val);
                    }
                }
                break;
            }
            case 2: // uint32
            case 3: // float32
            case 4: // ptr
            case 6: // color
                if (!reader.Skip(4)) {
                    return false;
                }
                break;
            case 5: // UTF-16LE string
                if (!reader.SkipUtf16CString()) {
                    return false;
                }
                break;
            case 7: // uint64
                if (!reader.Skip(8)) {
                    return false;
                }
                break;
            default:
                return false;
        }
    }
}

} // namespace

std::optional<std::string> ParseLocalizedNameFromAppInfoBuffer(
    uint32_t target_app_id,
    const uint8_t* data,
    size_t size) {
    if (target_app_id == 0 || data == nullptr || size < 8) {
        return std::nullopt;
    }

    BinaryReader header(data, 0, size);
    uint32_t magic = 0;
    uint32_t universe = 0;
    if (!header.ReadUint32(magic) || !header.ReadUint32(universe)) {
        return std::nullopt;
    }
    (void)universe;

    size_t entries_start = 0;
    size_t entries_end = size;
    size_t entry_header_bytes = 0;
    std::vector<std::string_view> string_table;
    const std::vector<std::string_view>* string_table_ptr = nullptr;

    if (magic == kMagicV29) {
        uint64_t str_offset = 0;
        if (!header.ReadUint64(str_offset) || str_offset < 16 || str_offset > size) {
            return std::nullopt;
        }
        entries_start = 16;
        entries_end = static_cast<size_t>(str_offset);
        entry_header_bytes = 60;

        BinaryReader str_reader(data, entries_end, size);
        uint32_t str_count = 0;
        if (!str_reader.ReadUint32(str_count)) {
            return std::nullopt;
        }
        // 防止恶意/损坏文件申请超大数组（每个字符串至少占 1 字节 '\0'）
        if (str_count > str_reader.Remaining()) {
            return std::nullopt;
        }
        string_table.reserve(str_count);
        for (uint32_t i = 0; i < str_count; ++i) {
            std::string_view s;
            if (!str_reader.ReadCString(s)) {
                return std::nullopt;
            }
            string_table.push_back(s);
        }
        string_table_ptr = &string_table;
    } else if (magic == kMagicV28) {
        entries_start = 8;
        entry_header_bytes = 60;
    } else if (magic == kMagicV27) {
        entries_start = 8;
        entry_header_bytes = 40;
    } else {
        return std::nullopt;
    }

    BinaryReader entries(data, entries_start, entries_end);
    while (entries.Remaining() >= 4) {
        uint32_t app_id = 0;
        if (!entries.ReadUint32(app_id)) {
            break;
        }
        if (app_id == 0) {
            break;
        }

        uint32_t entry_size = 0;
        if (!entries.ReadUint32(entry_size) || entry_size > entries.Remaining()) {
            break;
        }

        const size_t entry_begin = entries.Pos();
        const size_t entry_end = entry_begin + entry_size;

        if (app_id == target_app_id) {
            if (entry_size <= entry_header_bytes) {
                return std::nullopt;
            }
            BinaryReader kv_reader(data, entry_begin + entry_header_bytes, entry_end);
            LocalizedResult res;
            if (!ParseBinaryKvNode(kv_reader, string_table_ptr, KvStage::Root, 0, res)) {
                return std::nullopt;
            }
            if (!res.schinese.empty()) {
                return res.schinese;
            }
            if (!res.tchinese.empty()) {
                return res.tchinese;
            }
            return std::nullopt;
        }

        if (!entries.Skip(entry_size)) {
            break;
        }
    }

    return std::nullopt;
}

std::optional<std::string> ResolveLocalizedNameFromAppInfoFile(
    uint32_t target_app_id,
    const std::filesystem::path& steam_root) {
    if (target_app_id == 0 || steam_root.empty()) {
        return std::nullopt;
    }

    const std::filesystem::path appinfo_path = steam_root / "appcache" / "appinfo.vdf";
    std::error_code ec;
    if (!std::filesystem::exists(appinfo_path, ec)) {
        return std::nullopt;
    }

    std::ifstream ifs(appinfo_path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return std::nullopt;
    }

    const std::streamoff file_size_off = ifs.tellg();
    if (file_size_off <= 0 || static_cast<uint64_t>(file_size_off) > kMaxAppInfoFileBytes) {
        return std::nullopt;
    }

    const size_t file_size = static_cast<size_t>(file_size_off);
    std::vector<uint8_t> buffer(file_size);
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(file_size))) {
        return std::nullopt;
    }

    return ParseLocalizedNameFromAppInfoBuffer(target_app_id, buffer.data(), buffer.size());
}

} // namespace ts3steam
