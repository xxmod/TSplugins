#include "nickname_formatter.hpp"

#include <cstdint>

namespace ts3steam {

namespace {

std::string_view TrimAsciiWhitespace(std::string_view text) {
    while (!text.empty()) {
        const unsigned char c = static_cast<unsigned char>(text.front());
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            text.remove_prefix(1);
        } else {
            break;
        }
    }
    while (!text.empty()) {
        const unsigned char c = static_cast<unsigned char>(text.back());
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            text.remove_suffix(1);
        } else {
            break;
        }
    }
    return text;
}

size_t Utf8SequenceLength(unsigned char lead) {
    if ((lead & 0x80u) == 0x00u) {
        return 1;
    }
    if ((lead & 0xE0u) == 0xC0u) {
        return 2;
    }
    if ((lead & 0xF0u) == 0xE0u) {
        return 3;
    }
    if ((lead & 0xF8u) == 0xF0u) {
        return 4;
    }
    return 1;
}

} // namespace

size_t CountUtf8CodePoints(std::string_view utf8) {
    size_t count = 0;
    for (unsigned char b : utf8) {
        if ((b & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

std::string TruncateUtf8CodePoints(std::string_view utf8, size_t max_code_points) {
    if (max_code_points == 0 || utf8.empty()) {
        return {};
    }

    size_t pos = 0;
    size_t count = 0;
    while (pos < utf8.size() && count < max_code_points) {
        const unsigned char lead = static_cast<unsigned char>(utf8[pos]);
        if ((lead & 0xC0u) == 0x80u) {
            // 孤立续字节：跳过防止卡死
            ++pos;
            continue;
        }
        size_t seq_len = Utf8SequenceLength(lead);
        if (pos + seq_len > utf8.size()) {
            // 尾部不完整的多字节序列，停止在此之前
            break;
        }
        bool valid_cont = true;
        for (size_t i = 1; i < seq_len; ++i) {
            if ((static_cast<unsigned char>(utf8[pos + i]) & 0xC0u) != 0x80u) {
                valid_cont = false;
                break;
            }
        }
        if (!valid_cont) {
            ++pos;
            continue;
        }
        pos += seq_len;
        ++count;
    }
    return std::string(utf8.substr(0, pos));
}

bool IsValidUtf8(std::string_view utf8) {
    size_t pos = 0;
    while (pos < utf8.size()) {
        const unsigned char b0 = static_cast<unsigned char>(utf8[pos]);
        if (b0 <= 0x7Fu) {
            ++pos;
            continue;
        }
        size_t seq_len = 0;
        uint32_t cp = 0;
        if ((b0 & 0xE0u) == 0xC0u) {
            seq_len = 2;
            cp = b0 & 0x1Fu;
            if (cp < 0x02u) {
                return false; // 过长编码
            }
        } else if ((b0 & 0xF0u) == 0xE0u) {
            seq_len = 3;
            cp = b0 & 0x0Fu;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            seq_len = 4;
            cp = b0 & 0x07u;
        } else {
            return false;
        }

        if (pos + seq_len > utf8.size()) {
            return false;
        }
        for (size_t i = 1; i < seq_len; ++i) {
            const unsigned char bi = static_cast<unsigned char>(utf8[pos + i]);
            if ((bi & 0xC0u) != 0x80u) {
                return false;
            }
            cp = (cp << 6) | (bi & 0x3Fu);
        }
        if (seq_len == 3 && (cp < 0x0800u || (cp >= 0xD800u && cp <= 0xDFFFu))) {
            return false;
        }
        if (seq_len == 4 && (cp < 0x10000u || cp > 0x10FFFFu)) {
            return false;
        }
        pos += seq_len;
    }
    return true;
}

std::optional<std::string> FormatGameNickname(
    std::string_view base_nickname,
    std::string_view game_name,
    std::string_view format_template,
    size_t max_code_points,
    bool use_ellipsis) {
    const std::string_view clean_game = TrimAsciiWhitespace(game_name);
    if (clean_game.empty() || base_nickname.empty()) {
        return std::nullopt;
    }

    constexpr std::string_view kDefaultFormat = "[{game}]{name}";
    constexpr std::string_view kGameTag = "{game}";
    constexpr std::string_view kNameTag = "{name}";

    std::string_view tpl = format_template;
    size_t game_pos = tpl.find(kGameTag);
    size_t name_pos = tpl.find(kNameTag);
    if (game_pos == std::string_view::npos || name_pos == std::string_view::npos) {
        tpl = kDefaultFormat;
        game_pos = tpl.find(kGameTag);
        name_pos = tpl.find(kNameTag);
    }

    const size_t base_len = CountUtf8CodePoints(base_nickname);
    const size_t tpl_fixed_len =
        CountUtf8CodePoints(tpl) - CountUtf8CodePoints(kGameTag) - CountUtf8CodePoints(kNameTag);
    const size_t fixed_len = base_len + tpl_fixed_len;
    if (max_code_points <= fixed_len) {
        return std::nullopt;
    }

    const size_t avail = max_code_points - fixed_len;
    const size_t game_len = CountUtf8CodePoints(clean_game);

    std::string formatted_game;
    if (game_len <= avail) {
        formatted_game.assign(clean_game);
    } else if (use_ellipsis && avail >= 2) {
        formatted_game = TruncateUtf8CodePoints(clean_game, avail - 1);
        formatted_game.append("\xE2\x80\xA6"); // UTF-8 U+2026 '…'
    } else {
        formatted_game = TruncateUtf8CodePoints(clean_game, avail);
    }

    std::string result;
    result.reserve(tpl.size() + base_nickname.size() + formatted_game.size());
    if (game_pos < name_pos) {
        const size_t after_game = game_pos + kGameTag.size();
        result.append(tpl.substr(0, game_pos));
        result.append(formatted_game);
        result.append(tpl.substr(after_game, name_pos - after_game));
        result.append(base_nickname);
        result.append(tpl.substr(name_pos + kNameTag.size()));
    } else {
        const size_t after_name = name_pos + kNameTag.size();
        result.append(tpl.substr(0, name_pos));
        result.append(base_nickname);
        result.append(tpl.substr(after_name, game_pos - after_name));
        result.append(formatted_game);
        result.append(tpl.substr(game_pos + kGameTag.size()));
    }
    return result;
}

std::string StripFormattedGameTag(
    std::string_view nickname,
    std::string_view game_name,
    std::string_view format_template) {
    const std::string_view clean_game = TrimAsciiWhitespace(game_name);
    if (nickname.empty() || clean_game.empty()) {
        return std::string(nickname);
    }

    constexpr std::string_view kDefaultFormat = "[{game}]{name}";
    constexpr std::string_view kGameTag = "{game}";
    constexpr std::string_view kNameTag = "{name}";

    std::string_view tpl = format_template;
    size_t game_pos = tpl.find(kGameTag);
    size_t name_pos = tpl.find(kNameTag);
    if (game_pos == std::string_view::npos || name_pos == std::string_view::npos) {
        tpl = kDefaultFormat;
        game_pos = tpl.find(kGameTag);
        name_pos = tpl.find(kNameTag);
    }

    std::string prefix;
    std::string suffix;
    if (game_pos < name_pos) {
        const size_t after_game = game_pos + kGameTag.size();
        prefix.append(tpl.substr(0, game_pos));
        prefix.append(clean_game);
        prefix.append(tpl.substr(after_game, name_pos - after_game));
        suffix.append(tpl.substr(name_pos + kNameTag.size()));
    } else {
        const size_t after_name = name_pos + kNameTag.size();
        prefix.append(tpl.substr(0, name_pos));
        suffix.append(tpl.substr(after_name, game_pos - after_name));
        suffix.append(clean_game);
        suffix.append(tpl.substr(game_pos + kGameTag.size()));
    }

    if (prefix.empty() && suffix.empty()) {
        return std::string(nickname);
    }

    std::string_view cur = nickname;
    while (cur.size() > prefix.size() + suffix.size()) {
        const bool match_prefix =
            prefix.empty() || cur.substr(0, prefix.size()) == prefix;
        const bool match_suffix =
            suffix.empty() || cur.substr(cur.size() - suffix.size()) == suffix;
        if (!match_prefix || !match_suffix) {
            break;
        }
        cur.remove_prefix(prefix.size());
        cur.remove_suffix(suffix.size());
    }
    return std::string(cur);
}

} // namespace ts3steam
