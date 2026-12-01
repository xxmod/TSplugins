#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>

namespace ts3steam {

namespace {

std::string_view TrimLeft(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    return sv;
}

std::string_view TrimRight(std::string_view sv) {
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string_view Trim(std::string_view sv) {
    return TrimRight(TrimLeft(sv));
}

std::string ToLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ParseBool(std::string_view sv, bool fallback) {
    const std::string lower = ToLowerAscii(Trim(sv));
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        return false;
    }
    return fallback;
}

bool ParseUint32(std::string_view sv, uint32_t& out) {
    sv = Trim(sv);
    if (sv.empty()) {
        return false;
    }
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    auto res = std::from_chars(begin, end, out);
    return res.ec == std::errc{} && res.ptr == end;
}

} // namespace

std::string DefaultConfigContent() {
    return
        "; TeamSpeak 3 Steam Game Status 插件配置文件 (UTF-8)\n"
        "; 修改后可在 TS3 菜单 \"插件 -> Steam Game Status -> 重新加载配置\" 立即生效。\n"
        "\n"
        "[General]\n"
        "; 是否启用自动改名 (true / false)\n"
        "enabled=true\n"
        "; 昵称显示模板（支持 {game} 和 {name} 占位符，保留空格，默认 \"[{game}]{name}\"）\n"
        "format=[{game}]{name}\n"
        "; TS3 昵称最大字符数（默认 30，不建议超过服务端允许上限）\n"
        "max_length=30\n"
        "; 游戏名超长截断时是否在末尾加省略号 \"…\" (true / false)\n"
        "truncate_ellipsis=false\n"
        "; 状态变化防抖时间（毫秒），防止游戏闪退/重连时高频改名被服务器限流\n"
        "debounce_ms=1000\n"
        "; 非 Steam 游戏/软件的进程检测间隔（毫秒，默认 3000，设为 0 可关闭进程检测）\n"
        "process_poll_ms=3000\n"
        "; 未在 [Aliases] 指定简称时，是否优先使用 Steam 本地原生中文名 (true / false)\n"
        "prefer_chinese_name=true\n"
        "; 未能在 Steam 清单中找到游戏名时是否显示为 Steam#<AppID> (true / false)\n"
        "fallback_unknown_app=false\n"
        "; 是否在启动 TS3 时自动从云端拉取最新游戏规则库 (true / false)\n"
        "auto_update_rules=true\n"
        "; 云端规则库地址（留空关闭，可替换为镜像地址；本地配置优先级高于云端）\n"
        "rules_url=https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/rules.ini\n"
        "; 是否在启动 TS3 时自动检测并预下载插件本体更新到 A/B 备用槽位 (true / false)\n"
        "auto_update_core=true\n"
        "; 插件本体更新清单 manifest.json 地址（留空关闭）\n"
        "core_manifest_url=https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/release/manifest.json\n"
        "; 是否启用无操作自动显示离开 (true / false)\n"
        "idle_away_enabled=true\n"
        "; 鼠标、键盘与手柄均无操作多少分钟后显示离开（默认 5）\n"
        "idle_away_minutes=5\n"
        "; 自动离开时显示的标签文本（套用 format 模板，默认 \"离开\" -> \"[离开]用户名\"）\n"
        "idle_away_text=离开\n"
        "\n"
        "[IgnoreAppIds]\n"
        "; 忽略的 Steam 工具或壁纸软件，格式：AppID=备注名\n"
        "431960=Wallpaper Engine\n"
        "993090=Lossless Scaling\n"
        "629520=Soundpad\n"
        "250820=SteamVR\n"
        "228980=Steamworks Common Redistributables\n"
        "\n"
        "[Aliases]\n"
        "; 自定义游戏简称，格式：SteamAppID=显示名称（优先于 Steam 原名）\n"
        "; --- 竞技 / 射击 / 动作 ---\n"
        "10=CS 1.6\n"
        "730=CS2\n"
        "570=Dota 2\n"
        "578080=PUBG\n"
        "1172470=Apex\n"
        "359550=彩六\n"
        "365590=全境封锁\n"
        "252490=Rust\n"
        "271590=GTA5\n"
        "3240220=GTA5\n"
        "2507950=三角洲\n"
        "; --- 战地系列 ---\n"
        "1238820=战地3\n"
        "1238860=战地4\n"
        "1238880=战地:硬仗\n"
        "1238840=战地1\n"
        "1238810=战地5\n"
        "1517290=战地2042\n"
        "2807960=战地6\n"
        "; --- 竞速 / 模拟驾驶 ---\n"
        "1293830=地平线4\n"
        "1551360=地平线5\n"
        "2483190=地平线6\n"
        "2440510=极限竞速\n"
        "2399420=勒芒终极赛\n"
        "3059520=F1 25\n"
        "; --- 合作 / 派对 / 肉鸽 ---\n"
        "448510=胡闹厨房\n"
        "728880=胡闹厨房2\n"
        "1243830=胡闹厨房:全都好吃\n"
        "632360=雨中冒险2\n"
        "1260320=猛兽派对\n"
        "1426210=双人成行\n"
        "2001120=双影奇境\n"
        "962130=禁闭求生\n"
        "686200=破门而入\n"
        "512900=地痞街区\n"
        "1206610=橡胶强盗\n"
        "; --- 单机 / 模拟经营 / 独立佳作 ---\n"
        "70=半衰期\n"
        "620=传送门2\n"
        "255710=天际线\n"
        "949230=天际线2\n"
        "787480=逆转裁判123\n"
        "1145360=哈迪斯\n"
        "1145350=哈迪斯2\n"
        "246420=王国保卫战\n"
        "1147550=不予播出\n"
        "1086940=BG3\n"
        "2358720=黑神话:悟空\n"
        "1868140=潜水员戴夫\n"
        "; --- 音游 ---\n"
        "774181=节奏医生\n"
        "774171=喵斯快跑\n"
        "977950=冰与火之舞\n"
        "960170=DJMAX\n"
        "1477590=EZ2ON\n"
        "1761390=歌姬计划\n"
        "2288630=太鼓达人\n"
        "620980=节奏光剑\n"
        "952040=同步音律\n"
        "980610=Quaver\n"
        "1802720=星轨\n"
        "1058830=Spin Rhythm\n"
        "1282210=DEEMO\n"
        "247080=节奏地牢\n"
        "2073250=节奏裂隙\n"
        "1512940=Malody V\n"
        "; --- 魂系 / 类魂 ---\n"
        "211420=黑魂1\n"
        "570940=黑魂1\n"
        "236430=黑魂2\n"
        "335300=黑魂2\n"
        "374320=黑魂3\n"
        "1245620=法环\n"
        "2622380=法环:黑夜君临\n"
        "814380=只狼\n"
        "4115450=影之刃零\n"
        "1627720=匹诺曹\n"
        "485510=仁王\n"
        "1325200=仁王2\n"
        "3681010=仁王3\n"
        "1448440=卧龙\n"
        "1501750=堕落之主\n"
        "2277560=明末:渊虚之羽\n"
        "2680010=卡赞\n"
        "2407270=无限机兵\n"
        "367520=空洞骑士\n"
        "1030300=丝之歌\n"
        "1809540=九日\n"
        "617290=遗迹\n"
        "1282100=遗迹2\n"
        "678960=噬血代码\n"
        "1343240=记忆边境\n"
        "1110910=致命躯壳\n"
        "\n"
        "[ProcessAliases]\n"
        "; 非 Steam 游戏与创作软件进程映射（按从上到下优先级匹配，不区分大小写）\n"
        "; --- 竞技网游 ---\n"
        "League of Legends.exe=LOL\n"
        "LeagueClientUx.exe=LOL\n"
        "VALORANT-Win64-Shipping.exe=无畏契约\n"
        "VALORANT.exe=无畏契约\n"
        "DeltaForceClient-Win64-Shipping.exe=三角洲\n"
        "; --- 战地系列 ---\n"
        "bf3.exe=战地3\n"
        "bf4.exe=战地4\n"
        "bfh.exe=战地:硬仗\n"
        "bf1.exe=战地1\n"
        "bfv.exe=战地5\n"
        "BF2042.exe=战地2042\n"
        "bf6.exe=战地6\n"
        "; --- 原神与常见二游 ---\n"
        "YuanShen.exe=原神\n"
        "GenshinImpact.exe=原神\n"
        "StarRail.exe=星铁\n"
        "ZenlessZoneZero.exe=绝区零\n"
        "BH3.exe=崩坏3\n"
        "Wuthering Waves.exe=鸣潮\n"
        "Arknights.exe=明日方舟\n"
        "Endfield.exe=终末地\n"
        "AzurPromilia.exe=蓝色星原\n"
        "AzurPromiliaJP.exe=蓝色星原\n"
        "; --- 音游 ---\n"
        "osu!.exe=osu!\n"
        "; --- 暴雪战网 ---\n"
        "Overwatch.exe=守望先锋\n"
        "Wow.exe=魔兽世界\n"
        "WowClassic.exe=魔兽世界\n"
        "Hearthstone.exe=炉石传说\n"
        "Diablo IV.exe=暗黑4\n"
        "SC2_x64.exe=星际2\n"
        "; --- 其他非 Steam 端游 / 独立客户端 ---\n"
        "EscapeFromTarkov.exe=塔科夫\n"
        "UAGame.exe=暗区突围\n"
        "FortniteClient-Win64-Shipping.exe=堡垒之夜\n"
        "RocketLeague.exe=火箭联盟\n"
        "NarakaBladepoint.exe=永劫无间\n"
        "crossfire.exe=CF\n"
        "DNF.exe=DNF\n"
        "WorldOfTanks.exe=坦克世界\n"
        "WorldOfWarships.exe=战舰世界\n"
        "ffxiv_dx11.exe=FF14\n"
        "JX3ClientX64.exe=剑网3\n"
        "Minecraft.Windows.exe=我的世界\n"
        "RobloxPlayerBeta.exe=Roblox\n"
        "GTA6.exe=GTA6\n"
        "whiplash-nvidia.exe=GTA6\n"
        "victory.exe=GTA6\n"
        "game_scarlett_master.exe=GTA6\n"
        "; --- 魂系 / 类魂 (非 Steam / Mod 启动兼容) ---\n"
        "ProjectPBZ-Win64-Shipping.exe=影之刃零\n"
        "PBZ.exe=影之刃零\n"
        "eldenring.exe=法环\n"
        "sekiro.exe=只狼\n"
        "DarkSoulsIII.exe=黑魂3\n"
        "DarkSoulsII.exe=黑魂2\n"
        "DarkSoulsRemastered.exe=黑魂1\n"
        "DARKSOULS.exe=黑魂1\n"
        "; --- Adobe 创作软件 ---\n"
        "Photoshop.exe=Ps\n"
        "Lightroom.exe=LrC\n"
        "Adobe Premiere Pro.exe=Pr\n"
        "AfterFX.exe=Ae\n"
        "; --- IDE ---\n"
        "devenv.exe=VS\n"
        "Code.exe=VS Code\n"
        "idea64.exe=IDEA\n"
        "pycharm64.exe=PyCharm\n"
        "clion64.exe=CLion\n"
        "webstorm64.exe=WebStorm\n"
        "goland64.exe=GoLand\n"
        "rider64.exe=Rider\n"
        "studio64.exe=Android Studio\n"
        "Antigravity IDE.exe=Antigravity IDE\n"
        "Cursor.exe=Cursor\n"
        "Trae.exe=Trae\n"
        "Trae CN.exe=Trae\n"
        "Windsurf.exe=Windsurf\n"
        "Qoder.exe=Qoder\n"
        "Qoder CN.exe=Qoder\n"
        "; --- AI 工具 ---\n"
        "Antigravity.exe=Antigravity\n"
        "WorkBuddy.exe=WorkBuddy\n"
        "claude.exe=Claude Code\n"
        "codex.exe=Codex\n"
        "; --- 办公软件 (最低优先级) ---\n"
        "WINWORD.EXE=Word\n"
        "POWERPNT.EXE=PPT\n"
        "EXCEL.EXE=Excel\n"
        "wpp.exe=PPT\n"
        "et.exe=Excel\n"
        "wps.exe=Word\n";
}

namespace {

void ParseIniInternal(std::string_view content, bool include_general, PluginConfig& cfg) {
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.remove_prefix(3);
    }

    enum class Section { None, General, IgnoreAppIds, Aliases, ProcessAliases };
    Section section = Section::None;

    size_t start = 0;
    while (start <= content.size()) {
        size_t end = content.find('\n', start);
        if (end == std::string_view::npos) {
            end = content.size();
        }
        std::string_view line = content.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        const std::string_view trimmed = Trim(line);
        if (trimmed.empty() || trimmed.front() == ';' || trimmed.front() == '#') {
            start = end + 1;
            continue;
        }

        if (trimmed.front() == '[' && trimmed.back() == ']') {
            const std::string sec_name = ToLowerAscii(Trim(trimmed.substr(1, trimmed.size() - 2)));
            if (sec_name == "general") {
                section = include_general ? Section::General : Section::None;
            } else if (sec_name == "ignoreappids") {
                section = Section::IgnoreAppIds;
            } else if (sec_name == "aliases") {
                section = Section::Aliases;
            } else if (sec_name == "processaliases") {
                section = Section::ProcessAliases;
            } else {
                section = Section::None;
            }
            start = end + 1;
            continue;
        }

        const size_t eq_pos = line.find('=');
        if (eq_pos == std::string_view::npos) {
            if (section == Section::IgnoreAppIds) {
                uint32_t app_id = 0;
                if (ParseUint32(trimmed, app_id) && app_id != 0) {
                    cfg.ignore_app_ids.insert(app_id);
                }
            }
            start = end + 1;
            continue;
        }

        const std::string_view raw_key = Trim(line.substr(0, eq_pos));
        const std::string_view raw_val = line.substr(eq_pos + 1);

        switch (section) {
            case Section::General: {
                const std::string key = ToLowerAscii(raw_key);
                if (key == "enabled") {
                    cfg.enabled = ParseBool(raw_val, cfg.enabled);
                } else if (key == "format") {
                    // 故意保留等号右侧的空格，例如 "[{game}] {name}"
                    if (!raw_val.empty()) {
                        cfg.format = std::string(raw_val);
                    }
                } else if (key == "max_length") {
                    uint32_t val = 0;
                    if (ParseUint32(raw_val, val)) {
                        cfg.max_length = std::clamp<size_t>(val, 3, 64);
                    }
                } else if (key == "truncate_ellipsis") {
                    cfg.truncate_ellipsis = ParseBool(raw_val, cfg.truncate_ellipsis);
                } else if (key == "debounce_ms") {
                    uint32_t val = 0;
                    if (ParseUint32(raw_val, val)) {
                        cfg.debounce_ms = std::clamp<uint32_t>(val, 0, 10000);
                    }
                } else if (key == "process_poll_ms") {
                    uint32_t val = 0;
                    if (ParseUint32(raw_val, val)) {
                        cfg.process_poll_ms = (val == 0) ? 0u : std::clamp<uint32_t>(val, 500, 60000);
                    }
                } else if (key == "prefer_chinese_name") {
                    cfg.prefer_chinese_name = ParseBool(raw_val, cfg.prefer_chinese_name);
                } else if (key == "fallback_unknown_app") {
                    cfg.fallback_unknown_app = ParseBool(raw_val, cfg.fallback_unknown_app);
                } else if (key == "auto_update_rules") {
                    cfg.auto_update_rules = ParseBool(raw_val, cfg.auto_update_rules);
                } else if (key == "rules_url") {
                    cfg.rules_url = std::string(Trim(raw_val));
                } else if (key == "auto_update_core") {
                    cfg.auto_update_core = ParseBool(raw_val, cfg.auto_update_core);
                } else if (key == "core_manifest_url") {
                    cfg.core_manifest_url = std::string(Trim(raw_val));
                } else if (key == "idle_away_enabled") {
                    cfg.idle_away_enabled = ParseBool(raw_val, cfg.idle_away_enabled);
                } else if (key == "idle_away_minutes") {
                    uint32_t val = 0;
                    if (ParseUint32(raw_val, val)) {
                        cfg.idle_away_minutes = std::clamp<uint32_t>(val, 1, 1440);
                    }
                } else if (key == "idle_away_text") {
                    const std::string_view text = Trim(raw_val);
                    if (!text.empty()) {
                        cfg.idle_away_text = std::string(text);
                    }
                }
                break;
            }
            case Section::IgnoreAppIds: {
                uint32_t app_id = 0;
                if (ParseUint32(raw_key, app_id) && app_id != 0) {
                    cfg.ignore_app_ids.insert(app_id);
                }
                break;
            }
            case Section::Aliases: {
                uint32_t app_id = 0;
                const std::string_view alias = Trim(raw_val);
                if (ParseUint32(raw_key, app_id) && app_id != 0 && !alias.empty()) {
                    cfg.aliases[app_id] = std::string(alias);
                }
                break;
            }
            case Section::ProcessAliases: {
                const std::string_view display = Trim(raw_val);
                if (!raw_key.empty() && !display.empty()) {
                    cfg.process_aliases.push_back(
                        ProcessAlias{std::string(raw_key), std::string(display)});
                }
                break;
            }
            case Section::None:
                break;
        }

        start = end + 1;
    }
}

} // namespace

PluginConfig ParseConfigString(std::string_view content) {
    PluginConfig cfg;
    ParseIniInternal(content, true, cfg);
    return cfg;
}

PluginConfig LoadOrCreateConfig(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        const std::string def = DefaultConfigContent();
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(def.data(), static_cast<std::streamsize>(def.size()));
            ofs.close();
        }
        return ParseConfigString(def);
    }

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return ParseConfigString(DefaultConfigContent());
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return ParseConfigString(oss.str());
}

RemoteRules ParseRemoteRulesString(std::string_view content) {
    PluginConfig tmp;
    ParseIniInternal(content, false, tmp);
    RemoteRules rules;
    rules.ignore_app_ids = std::move(tmp.ignore_app_ids);
    rules.aliases = std::move(tmp.aliases);
    rules.process_aliases = std::move(tmp.process_aliases);
    return rules;
}

RemoteRules LoadRemoteRulesFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        return {};
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return ParseRemoteRulesString(oss.str());
}

PluginConfig MergeRemoteRules(const PluginConfig& local_cfg, const RemoteRules& remote) {
    if (remote.IsEmpty()) {
        return local_cfg;
    }

    PluginConfig merged = local_cfg;

    for (uint32_t id : remote.ignore_app_ids) {
        merged.ignore_app_ids.insert(id);
    }

    for (const auto& [id, name] : remote.aliases) {
        merged.aliases.emplace(id, name); // emplace 仅在本地没有该 id 时插入，保证本地优先
    }

    std::unordered_set<std::string> seen_exes;
    seen_exes.reserve(merged.process_aliases.size() + remote.process_aliases.size());
    for (const auto& item : merged.process_aliases) {
        seen_exes.insert(ToLowerAscii(item.exe_name));
    }
    for (const auto& item : remote.process_aliases) {
        std::string lower = ToLowerAscii(item.exe_name);
        if (seen_exes.insert(std::move(lower)).second) {
            merged.process_aliases.push_back(item);
        }
    }

    return merged;
}

} // namespace ts3steam
