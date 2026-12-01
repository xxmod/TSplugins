#include "ab_slot.hpp"
#include "config.hpp"
#include "idle_detector.hpp"
#include "nickname_formatter.hpp"
#include "process_detector.hpp"
#include "state_controller.hpp"
#include "steam_appinfo.hpp"
#include "steam_detector.hpp"

#include <cstring>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace {

int g_passed = 0;
int g_failed = 0;

void ExpectTrue(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " 断言失败: " << expr << "\n";
        ++g_failed;
    } else {
        ++g_passed;
    }
}

template <typename A, typename B>
void ExpectEq(const A& a, const B& b, const char* expr, const char* file, int line) {
    if (!(a == b)) {
        std::cerr << "[FAIL] " << file << ":" << line << " 相等断言失败: " << expr << "\n";
        ++g_failed;
    } else {
        ++g_passed;
    }
}

#define EXPECT_TRUE(x) ExpectTrue(static_cast<bool>(x), #x, __FILE__, __LINE__)
#define EXPECT_EQ(a, b) ExpectEq((a), (b), #a " == " #b, __FILE__, __LINE__)

class MockClientBridge final : public ts3steam::IClientBridge {
public:
    struct Server {
        bool connected = false;
        std::string nickname;
    };

    uint64_t active_schid = 0;
    std::map<uint64_t, Server> servers;
    std::vector<std::pair<uint64_t, std::string>> set_calls;
    std::vector<std::string> logs;
    std::optional<ts3steam::PersistedNickState> persisted_state;

    uint64_t GetCurrentServerConnectionHandlerID() override {
        return active_schid;
    }

    bool IsConnected(uint64_t schid) override {
        auto it = servers.find(schid);
        return it != servers.end() && it->second.connected;
    }

    std::optional<std::string> GetSelfNickname(uint64_t schid) override {
        auto it = servers.find(schid);
        if (it == servers.end() || !it->second.connected) {
            return std::nullopt;
        }
        return it->second.nickname;
    }

    bool SetSelfNickname(uint64_t schid, const std::string& nickname) override {
        auto it = servers.find(schid);
        if (it == servers.end() || !it->second.connected) {
            return false;
        }
        it->second.nickname = nickname;
        set_calls.emplace_back(schid, nickname);
        return true;
    }

    void LogInfo(const std::string& msg) override {
        logs.push_back("[INFO] " + msg);
    }

    void LogWarn(const std::string& msg) override {
        logs.push_back("[WARN] " + msg);
    }

    void SavePersistedNickState(const ts3steam::PersistedNickState& state) override {
        persisted_state = state;
    }

    std::optional<ts3steam::PersistedNickState> LoadPersistedNickState() override {
        return persisted_state;
    }

    void ClearPersistedNickState() override {
        persisted_state.reset();
    }
};

ts3steam::PluginConfig MakeTestConfig() {
    return ts3steam::ParseConfigString(ts3steam::DefaultConfigContent());
}

void TestUtf8Formatter() {
    using namespace ts3steam;

    EXPECT_EQ(CountUtf8CodePoints("Hello"), size_t(5));
    EXPECT_EQ(CountUtf8CodePoints("黑神话悟空"), size_t(5));
    EXPECT_EQ(CountUtf8CodePoints("玩家🎮A"), size_t(4));

    const std::string cut_zh = TruncateUtf8CodePoints("黑神话悟空", 3);
    EXPECT_EQ(cut_zh, std::string("黑神话"));
    EXPECT_TRUE(IsValidUtf8(cut_zh));

    const std::string cut_emoji = TruncateUtf8CodePoints("🎮🔥CS2", 2);
    EXPECT_EQ(cut_emoji, std::string("🎮🔥"));
    EXPECT_TRUE(IsValidUtf8(cut_emoji));

    // 默认模板 [{game}]{name}，刚好 30 字符内不截断
    auto exact = FormatGameNickname("Player", "Counter-Strike 2", "[{game}]{name}", 30, false);
    EXPECT_TRUE(exact.has_value());
    EXPECT_EQ(*exact, std::string("[Counter-Strike 2]Player"));
    EXPECT_EQ(CountUtf8CodePoints(*exact), size_t(24));

    // 超长截断（保留完整原名与方括号，按中文码点边界截断游戏名）
    // "小明同学" 4 + "[]" 2 = 6 固定字符，15 - 6 = 9 个可用字符 -> "赛博朋克2077："
    auto trunc = FormatGameNickname("小明同学", "赛博朋克2077：往日之影终极典藏版", "[{game}]{name}", 15, false);
    EXPECT_TRUE(trunc.has_value());
    EXPECT_TRUE(IsValidUtf8(*trunc));
    EXPECT_EQ(CountUtf8CodePoints(*trunc), size_t(15));
    EXPECT_EQ(*trunc, std::string("[赛博朋克2077：]小明同学"));

    // 启用省略号
    auto ellipsis = FormatGameNickname("小明同学", "赛博朋克2077：往日之影", "[{game}]{name}", 15, true);
    EXPECT_TRUE(ellipsis.has_value());
    EXPECT_TRUE(IsValidUtf8(*ellipsis));
    EXPECT_EQ(CountUtf8CodePoints(*ellipsis), size_t(15));
    EXPECT_EQ(*ellipsis, std::string("[赛博朋克2077…]小明同学"));

    // 仅剩 1 个字符空间时仍保留完整原名并拼接 1 个字符
    auto one_char = FormatGameNickname("0123456789012345678901", "CS2", "[{game}]{name}", 25, true);
    EXPECT_TRUE(one_char.has_value());
    EXPECT_EQ(*one_char, std::string("[C]0123456789012345678901"));

    // 自定义顺序模板（含空格）与无效模板回退测试
    auto space_tpl = FormatGameNickname("Player", "CS2", "[{game}] {name}", 30, false);
    EXPECT_TRUE(space_tpl.has_value());
    EXPECT_EQ(*space_tpl, std::string("[CS2] Player"));

    auto suffix_tpl = FormatGameNickname("Player", "CS2", "{name} - {game}", 30, false);
    EXPECT_TRUE(suffix_tpl.has_value());
    EXPECT_EQ(*suffix_tpl, std::string("Player - CS2"));

    auto invalid_tpl = FormatGameNickname("Player", "CS2", "invalid_tpl", 30, false);
    EXPECT_TRUE(invalid_tpl.has_value());
    EXPECT_EQ(*invalid_tpl, std::string("[CS2]Player"));

    // 原昵称占满空间时放弃修改 (23 + 2 = 25 >= 25)
    auto no_room = FormatGameNickname("这是一个超级无敌长的测试原昵称啊啊啊啊啊啊啊啊", "CS2", "[{game}]{name}", 25, false);
    EXPECT_TRUE(!no_room.has_value());
}

void TestConfigParser() {
    using namespace ts3steam;

    const std::string ini =
        "\xEF\xBB\xBF" // UTF-8 BOM
        "; 注释\n"
        "[General]\r\n"
        "enabled=false\r\n"
        "format=[{game}] {name}\r\n"
        "max_length=28\r\n"
        "truncate_ellipsis=true\r\n"
        "debounce_ms=500\r\n"
        "prefer_chinese_name=false\r\n"
        "fallback_unknown_app=true\r\n"
        "[IgnoreAppIds]\r\n"
        "431960=Wallpaper Engine\r\n"
        "993090\r\n"
        "[Aliases]\r\n"
        "730 = CS2\r\n"
        "2358720 = 黑神话:悟空\r\n";

    PluginConfig cfg = ParseConfigString(ini);
    EXPECT_EQ(cfg.enabled, false);
    EXPECT_EQ(cfg.format, std::string("[{game}] {name}"));
    EXPECT_EQ(cfg.max_length, size_t(28));
    EXPECT_EQ(cfg.truncate_ellipsis, true);
    EXPECT_EQ(cfg.debounce_ms, uint32_t(500));
    EXPECT_EQ(cfg.prefer_chinese_name, false);
    EXPECT_EQ(cfg.fallback_unknown_app, true);
    EXPECT_TRUE(cfg.ignore_app_ids.count(431960) == 1);
    EXPECT_TRUE(cfg.ignore_app_ids.count(993090) == 1);
    EXPECT_EQ(cfg.aliases[730], std::string("CS2"));
    EXPECT_EQ(cfg.aliases[2358720], std::string("黑神话:悟空"));

    // 验证默认模板中的 format=[{game}]{name} 及常用简称/忽略项
    PluginConfig def = MakeTestConfig();
    EXPECT_EQ(def.enabled, true);
    EXPECT_EQ(def.format, std::string("[{game}]{name}"));
    EXPECT_EQ(def.max_length, size_t(30));
    EXPECT_EQ(def.process_poll_ms, uint32_t(3000));
    EXPECT_EQ(def.prefer_chinese_name, true);
    EXPECT_TRUE(!def.process_aliases.empty());
    EXPECT_TRUE(def.ignore_app_ids.count(431960) == 1);
    EXPECT_TRUE(def.ignore_app_ids.count(228980) == 1);
    EXPECT_EQ(def.aliases[271590], std::string("GTA5"));
    EXPECT_EQ(def.aliases[3240220], std::string("GTA5"));
    EXPECT_EQ(def.aliases[1238810], std::string("战地5"));
    EXPECT_EQ(def.aliases[2807960], std::string("战地6"));
    EXPECT_EQ(def.aliases[448510], std::string("胡闹厨房"));
    EXPECT_EQ(def.aliases[728880], std::string("胡闹厨房2"));
    EXPECT_EQ(def.aliases[1243830], std::string("胡闹厨房:全都好吃"));
    EXPECT_EQ(def.aliases[1145360], std::string("哈迪斯"));
    EXPECT_EQ(def.aliases[1145350], std::string("哈迪斯2"));
    EXPECT_EQ(def.aliases[359550], std::string("彩六"));
    EXPECT_EQ(def.aliases[2507950], std::string("三角洲"));
    EXPECT_EQ(def.aliases[1868140], std::string("潜水员戴夫"));
}

void TestVdfAndAcfParser() {
    using namespace ts3steam;

    const std::string vdf = R"(
"libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
		"apps"
		{
			"730"		"12345"
		}
	}
	"1"
	{
		"path"		"D:\\SteamLibrary"
		"apps"
		{
			"2358720"		"67890"
		}
	}
}
)";
    const auto libs = ParseLibraryFoldersVdf(vdf);
    EXPECT_EQ(libs.size(), size_t(2));
    EXPECT_EQ(libs[0], std::string("C:\\Program Files (x86)\\Steam"));
    EXPECT_EQ(libs[1], std::string("D:\\SteamLibrary"));

    const std::string acf = R"(
"AppState"
{
	"appid"		"2358720"
	"name"		"Black Myth: Wukong"
	"UserConfig"
	{
		"name"		"ShouldBeIgnored"
	}
}
)";
    const auto name = ParseAppManifestName(acf);
    EXPECT_TRUE(name.has_value());
    EXPECT_EQ(*name, std::string("Black Myth: Wukong"));
}

void TestStateControllerLifecycle() {
    using namespace ts3steam;

    MockClientBridge bridge;
    bridge.active_schid = 1;
    bridge.servers[1] = {true, "张三"};
    bridge.servers[2] = {true, "ZhangSan"};

    StateController ctrl(bridge, MakeTestConfig());

    // 1. 启动游戏 -> 当前激活服务器改名
    ctrl.OnGameDetected(ActiveGame{730, "CS2"});
    EXPECT_EQ(bridge.servers[1].nickname, std::string("[CS2]张三"));
    EXPECT_EQ(bridge.servers[2].nickname, std::string("ZhangSan"));

    // 2. 切换游戏 A -> 游戏 B：绝不叠加前后缀
    ctrl.OnGameDetected(ActiveGame{570, "Dota 2"});
    EXPECT_EQ(bridge.servers[1].nickname, std::string("[Dota 2]张三"));

    // 3. 玩游戏期间切换服务器标签页 1 -> 2：先恢复 1，再修改 2
    bridge.active_schid = 2;
    ctrl.OnActiveServerChanged(2);
    EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
    EXPECT_EQ(bridge.servers[2].nickname, std::string("[Dota 2]ZhangSan"));

    // 4. 关闭游戏 -> 恢复标签页 2
    ctrl.OnGameDetected(std::nullopt);
    EXPECT_EQ(bridge.servers[2].nickname, std::string("ZhangSan"));

    // 5. 玩游戏期间用户手动改名 -> 不被覆盖，关闭游戏也不强行改回旧名
    ctrl.OnGameDetected(ActiveGame{730, "CS2"});
    EXPECT_EQ(bridge.servers[2].nickname, std::string("[CS2]ZhangSan"));
    bridge.servers[2].nickname = "手工新名字";
    ctrl.OnSelfNicknameUpdated(2, "手工新名字");
    ctrl.OnGameDetected(std::nullopt);
    EXPECT_EQ(bridge.servers[2].nickname, std::string("手工新名字"));

    // 6. 玩着游戏时连接上新的激活标签页 -> 自动加上显示格式
    bridge.servers[3] = {false, "Player3"};
    bridge.active_schid = 3;
    ctrl.OnActiveServerChanged(3);
    ctrl.OnGameDetected(ActiveGame{1172470, "Apex"});
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3")); // 未连上不改
    bridge.servers[3].connected = true;
    ctrl.OnConnectStatusChanged(3, true);
    EXPECT_EQ(bridge.servers[3].nickname, std::string("[Apex]Player3"));

    // 7. 暂停开关 -> 立即恢复原名；重新启用 -> 立即应用
    ctrl.SetEnabled(false);
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3"));
    ctrl.SetEnabled(true);
    EXPECT_EQ(bridge.servers[3].nickname, std::string("[Apex]Player3"));

    // 8. 热重载配置（更改简称 & 忽略列表）
    PluginConfig new_cfg = MakeTestConfig();
    new_cfg.aliases[1172470] = "Apex Legends";
    ctrl.ReloadConfig(new_cfg, ActiveGame{1172470, "Apex Legends"});
    EXPECT_EQ(bridge.servers[3].nickname, std::string("[Apex Legends]Player3"));

    // 9. 插件卸载恢复
    ctrl.RestoreAll();
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3"));

    // 10. 相同昵称不重复发包（Anti-Flood 检查）
    const size_t calls_before = bridge.set_calls.size();
    ctrl.OnGameDetected(ActiveGame{1172470, "Apex Legends"});
    EXPECT_EQ(bridge.set_calls.size(), calls_before + 1);
    ctrl.OnGameDetected(ActiveGame{1172470, "Apex Legends"});
    EXPECT_EQ(bridge.set_calls.size(), calls_before + 1);
}

void AppendU32(std::vector<uint8_t>& buf, uint32_t v) {
    const size_t pos = buf.size();
    buf.resize(pos + 4);
    std::memcpy(buf.data() + pos, &v, 4);
}

void AppendU64(std::vector<uint8_t>& buf, uint64_t v) {
    const size_t pos = buf.size();
    buf.resize(pos + 8);
    std::memcpy(buf.data() + pos, &v, 8);
}

void AppendCStr(std::vector<uint8_t>& buf, const std::string& s) {
    buf.insert(buf.end(), s.begin(), s.end());
    buf.push_back(0);
}

void AppendZeros(std::vector<uint8_t>& buf, size_t n) {
    buf.insert(buf.end(), n, 0);
}

void TestBinaryAppInfoParser() {
    using namespace ts3steam;

    // 1. 构造 v29 (0x07564429) 二进制缓冲，包含两个 AppID 条目：
    //    - 100: 仅有 tchinese，无 schinese
    //    - 200: 同时有 schinese 和 tchinese，外加跳过无关 uint32/uint64 字段
    std::vector<uint8_t> buf;
    AppendU32(buf, 0x07564429u);
    AppendU32(buf, 1u);
    const size_t str_offset_pos = buf.size();
    AppendU64(buf, 0u); // 占位

    // Entry 1: AppID 100
    {
        std::vector<uint8_t> kv;
        AppendZeros(kv, 60); // v29 entry header
        kv.push_back(0); AppendU32(kv, 0); // "appinfo"
        kv.push_back(0); AppendU32(kv, 1); // "common"
        kv.push_back(0); AppendU32(kv, 2); // "name_localized"
        kv.push_back(1); AppendU32(kv, 4); AppendCStr(kv, "繁體測試"); // "tchinese"
        kv.push_back(8); // end name_localized
        kv.push_back(8); // end common
        kv.push_back(8); // end appinfo
        kv.push_back(8); // root end

        AppendU32(buf, 100u);
        AppendU32(buf, static_cast<uint32_t>(kv.size()));
        buf.insert(buf.end(), kv.begin(), kv.end());
    }

    // Entry 2: AppID 200
    {
        std::vector<uint8_t> kv;
        AppendZeros(kv, 60);
        kv.push_back(0); AppendU32(kv, 0); // "appinfo"
        kv.push_back(2); AppendU32(kv, 5); AppendU32(kv, 200u); // "appid" = 200 (uint32)
        kv.push_back(0); AppendU32(kv, 1); // "common"
        kv.push_back(7); AppendU32(kv, 6); AppendU64(kv, 123456789ull); // "extra64" = uint64
        kv.push_back(0); AppendU32(kv, 2); // "name_localized"
        kv.push_back(1); AppendU32(kv, 4); AppendCStr(kv, "繁體中文名"); // "tchinese"
        kv.push_back(1); AppendU32(kv, 3); AppendCStr(kv, "简体中文名"); // "schinese"
        kv.push_back(8); // end name_localized
        kv.push_back(8); // end common
        kv.push_back(8); // end appinfo
        kv.push_back(8); // root end

        AppendU32(buf, 200u);
        AppendU32(buf, static_cast<uint32_t>(kv.size()));
        buf.insert(buf.end(), kv.begin(), kv.end());
    }

    AppendU32(buf, 0u); // EOF marker

    const uint64_t str_offset = buf.size();
    std::memcpy(buf.data() + str_offset_pos, &str_offset, 8);
    const std::vector<std::string> strings = {
        "appinfo", "common", "name_localized", "schinese", "tchinese", "appid", "extra64"
    };
    AppendU32(buf, static_cast<uint32_t>(strings.size()));
    for (const auto& s : strings) {
        AppendCStr(buf, s);
    }

    auto res100 = ParseLocalizedNameFromAppInfoBuffer(100u, buf.data(), buf.size());
    EXPECT_TRUE(res100.has_value());
    EXPECT_EQ(*res100, std::string("繁體測試"));

    auto res200 = ParseLocalizedNameFromAppInfoBuffer(200u, buf.data(), buf.size());
    EXPECT_TRUE(res200.has_value());
    EXPECT_EQ(*res200, std::string("简体中文名"));

    auto res999 = ParseLocalizedNameFromAppInfoBuffer(999u, buf.data(), buf.size());
    EXPECT_TRUE(!res999.has_value());

    // 截断损坏缓冲区不应崩溃
    auto truncated = ParseLocalizedNameFromAppInfoBuffer(200u, buf.data(), 32);
    EXPECT_TRUE(!truncated.has_value());

    // 2. 构造 v28 (0x07564428) 行内键测试
    std::vector<uint8_t> v28;
    AppendU32(v28, 0x07564428u);
    AppendU32(v28, 1u);
    {
        std::vector<uint8_t> kv;
        AppendZeros(kv, 60);
        kv.push_back(0); AppendCStr(kv, "appinfo");
        kv.push_back(0); AppendCStr(kv, "common");
        kv.push_back(0); AppendCStr(kv, "name_localized");
        kv.push_back(1); AppendCStr(kv, "schinese"); AppendCStr(kv, "老版本中文");
        kv.push_back(8);
        kv.push_back(8);
        kv.push_back(8);
        kv.push_back(8);

        AppendU32(v28, 300u);
        AppendU32(v28, static_cast<uint32_t>(kv.size()));
        v28.insert(v28.end(), kv.begin(), kv.end());
    }
    AppendU32(v28, 0u);
    auto res300 = ParseLocalizedNameFromAppInfoBuffer(300u, v28.data(), v28.size());
    EXPECT_TRUE(res300.has_value());
    EXPECT_EQ(*res300, std::string("老版本中文"));
}

void TestProcessDetector() {
    using namespace ts3steam;
    PluginConfig def = MakeTestConfig();

    // 大小写无关匹配与主流非 Steam 游戏/Adobe 软件覆盖
    auto m_ps = MatchRunningProcessAlias({"explorer.exe", "photoshop.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ps.has_value());
    EXPECT_EQ(*m_ps, std::string("Ps"));

    auto m_val = MatchRunningProcessAlias({"VALORANT-Win64-Shipping.exe"}, def.process_aliases);
    EXPECT_TRUE(m_val.has_value());
    EXPECT_EQ(*m_val, std::string("无畏契约"));

    auto m_df = MatchRunningProcessAlias({"DeltaForceClient-Win64-Shipping.exe"}, def.process_aliases);
    EXPECT_TRUE(m_df.has_value());
    EXPECT_EQ(*m_df, std::string("三角洲"));

    auto m_ys = MatchRunningProcessAlias({"yuanshen.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ys.has_value());
    EXPECT_EQ(*m_ys, std::string("原神"));

    auto m_lrc = MatchRunningProcessAlias({"Lightroom.exe"}, def.process_aliases);
    EXPECT_TRUE(m_lrc.has_value());
    EXPECT_EQ(*m_lrc, std::string("LrC"));

    auto m_pr = MatchRunningProcessAlias({"Adobe Premiere Pro.exe"}, def.process_aliases);
    EXPECT_TRUE(m_pr.has_value());
    EXPECT_EQ(*m_pr, std::string("Pr"));

    auto m_ae = MatchRunningProcessAlias({"AfterFX.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ae.has_value());
    EXPECT_EQ(*m_ae, std::string("Ae"));

    auto m_osu = MatchRunningProcessAlias({"osu!.exe"}, def.process_aliases);
    EXPECT_TRUE(m_osu.has_value());
    EXPECT_EQ(*m_osu, std::string("osu!"));

    auto m_eft = MatchRunningProcessAlias({"EscapeFromTarkov.exe"}, def.process_aliases);
    EXPECT_TRUE(m_eft.has_value());
    EXPECT_EQ(*m_eft, std::string("塔科夫"));

    auto m_ow = MatchRunningProcessAlias({"Overwatch.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ow.has_value());
    EXPECT_EQ(*m_ow, std::string("守望先锋"));

    auto m_ff = MatchRunningProcessAlias({"ffxiv_dx11.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ff.has_value());
    EXPECT_EQ(*m_ff, std::string("FF14"));

    auto m_mc = MatchRunningProcessAlias({"Minecraft.Windows.exe"}, def.process_aliases);
    EXPECT_TRUE(m_mc.has_value());
    EXPECT_EQ(*m_mc, std::string("我的世界"));

    auto m_ak = MatchRunningProcessAlias({"Arknights.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ak.has_value());
    EXPECT_EQ(*m_ak, std::string("明日方舟"));

    auto m_az = MatchRunningProcessAlias({"AzurPromilia.exe"}, def.process_aliases);
    EXPECT_TRUE(m_az.has_value());
    EXPECT_EQ(*m_az, std::string("蓝色星原"));

    for (const char* gta6_exe : {
             "GTA6.exe",
             "whiplash-nvidia.exe",
             "victory.exe",
             "game_scarlett_master.exe"}) {
        auto m_gta6 = MatchRunningProcessAlias({gta6_exe}, def.process_aliases);
        EXPECT_TRUE(m_gta6.has_value());
        EXPECT_EQ(*m_gta6, std::string("GTA6"));
    }

    const std::pair<const char*, const char*> bf_cases[] = {
        {"bf3.exe", "战地3"},
        {"bf4.exe", "战地4"},
        {"bfh.exe", "战地:硬仗"},
        {"bf1.exe", "战地1"},
        {"bfv.exe", "战地5"},
        {"BF2042.exe", "战地2042"},
        {"bf6.exe", "战地6"},
    };
    for (const auto& [exe, expected] : bf_cases) {
        auto m_bf = MatchRunningProcessAlias({exe}, def.process_aliases);
        EXPECT_TRUE(m_bf.has_value());
        EXPECT_EQ(*m_bf, std::string(expected));
    }

    // 优先级校验：同时开着 PS 和 LOL 时优先显示 LOL；同时开着 IDE 和 LOL 时优先显示 LOL
    auto m_prio = MatchRunningProcessAlias({"Photoshop.exe", "League of Legends.exe"}, def.process_aliases);
    EXPECT_TRUE(m_prio.has_value());
    EXPECT_EQ(*m_prio, std::string("LOL"));

    auto m_ide_prio = MatchRunningProcessAlias({"Antigravity.exe", "League of Legends.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ide_prio.has_value());
    EXPECT_EQ(*m_ide_prio, std::string("LOL"));

    // IDE 优先级高于 AI 工具
    auto m_ide_over_ai_1 = MatchRunningProcessAlias({"Antigravity.exe", "Code.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ide_over_ai_1.has_value());
    EXPECT_EQ(*m_ide_over_ai_1, std::string("VS Code"));

    auto m_ide_over_ai_2 = MatchRunningProcessAlias({"WorkBuddy.exe", "idea64.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ide_over_ai_2.has_value());
    EXPECT_EQ(*m_ide_over_ai_2, std::string("IDEA"));

    auto m_ide_over_ai_3 = MatchRunningProcessAlias({"Antigravity.exe", "Antigravity IDE.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ide_over_ai_3.has_value());
    EXPECT_EQ(*m_ide_over_ai_3, std::string("Antigravity IDE"));

    for (const auto& [exe, expected] : {
             std::pair{"devenv.exe", "VS"},
             std::pair{"Code.exe", "VS Code"},
             std::pair{"idea64.exe", "IDEA"},
             std::pair{"Antigravity.exe", "Antigravity"},
             std::pair{"Antigravity IDE.exe", "Antigravity IDE"},
             std::pair{"codex.exe", "Codex"},
             std::pair{"claude.exe", "Claude Code"},
             std::pair{"Cursor.exe", "Cursor"},
             std::pair{"Trae.exe", "Trae"},
             std::pair{"Trae CN.exe", "Trae"},
             std::pair{"WorkBuddy.exe", "WorkBuddy"},
             std::pair{"WINWORD.EXE", "Word"},
             std::pair{"POWERPNT.EXE", "PPT"},
             std::pair{"EXCEL.EXE", "Excel"},
             std::pair{"wpp.exe", "PPT"},
             std::pair{"et.exe", "Excel"},
             std::pair{"wps.exe", "Word"}}) {
        auto m_ide = MatchRunningProcessAlias({exe}, def.process_aliases);
        EXPECT_TRUE(m_ide.has_value());
        EXPECT_EQ(*m_ide, std::string(expected));
    }

    // 办公软件最低优先级校验
    auto m_ai_over_office_1 = MatchRunningProcessAlias({"WINWORD.EXE", "codex.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ai_over_office_1.has_value());
    EXPECT_EQ(*m_ai_over_office_1, std::string("Codex"));

    auto m_ai_over_office_2 = MatchRunningProcessAlias({"wps.exe", "Antigravity.exe"}, def.process_aliases);
    EXPECT_TRUE(m_ai_over_office_2.has_value());
    EXPECT_EQ(*m_ai_over_office_2, std::string("Antigravity"));

    auto m_wps_ppt_over_wps = MatchRunningProcessAlias({"wps.exe", "wpp.exe"}, def.process_aliases);
    EXPECT_TRUE(m_wps_ppt_over_wps.has_value());
    EXPECT_EQ(*m_wps_ppt_over_wps, std::string("PPT"));

    // 类魂游戏 Aliases 与 ProcessAliases（含黑魂 / 影之刃零，且优先级高于 Adobe/IDE/AI/Office）
    for (const auto& [appid, expected] : {
             std::pair{uint32_t(211420), "黑魂1"},
             std::pair{uint32_t(570940), "黑魂1"},
             std::pair{uint32_t(236430), "黑魂2"},
             std::pair{uint32_t(335300), "黑魂2"},
             std::pair{uint32_t(374320), "黑魂3"},
             std::pair{uint32_t(1245620), "法环"},
             std::pair{uint32_t(2622380), "法环:黑夜君临"},
             std::pair{uint32_t(814380), "只狼"},
             std::pair{uint32_t(4115450), "影之刃零"},
             std::pair{uint32_t(1627720), "匹诺曹"},
             std::pair{uint32_t(485510), "仁王"},
             std::pair{uint32_t(1325200), "仁王2"},
             std::pair{uint32_t(3681010), "仁王3"},
             std::pair{uint32_t(1448440), "卧龙"},
             std::pair{uint32_t(1501750), "堕落之主"},
             std::pair{uint32_t(2277560), "明末:渊虚之羽"},
             std::pair{uint32_t(2680010), "卡赞"},
             std::pair{uint32_t(2407270), "无限机兵"},
             std::pair{uint32_t(367520), "空洞骑士"},
             std::pair{uint32_t(1030300), "丝之歌"},
             std::pair{uint32_t(1809540), "九日"},
             std::pair{uint32_t(617290), "遗迹"},
             std::pair{uint32_t(1282100), "遗迹2"},
             std::pair{uint32_t(678960), "噬血代码"},
             std::pair{uint32_t(1343240), "记忆边境"},
             std::pair{uint32_t(1110910), "致命躯壳"}}) {
        EXPECT_EQ(def.aliases.at(appid), std::string(expected));
    }

    for (const auto& [exe, expected] : {
             std::pair{"ProjectPBZ-Win64-Shipping.exe", "影之刃零"},
             std::pair{"PBZ.exe", "影之刃零"},
             std::pair{"eldenring.exe", "法环"},
             std::pair{"sekiro.exe", "只狼"},
             std::pair{"DarkSoulsIII.exe", "黑魂3"},
             std::pair{"DarkSoulsII.exe", "黑魂2"},
             std::pair{"DarkSoulsRemastered.exe", "黑魂1"},
             std::pair{"DARKSOULS.exe", "黑魂1"}}) {
        auto m_souls = MatchRunningProcessAlias({exe}, def.process_aliases);
        EXPECT_TRUE(m_souls.has_value());
        EXPECT_EQ(*m_souls, std::string(expected));
    }

    auto m_souls_over_ide = MatchRunningProcessAlias(
        {"Code.exe", "WINWORD.EXE", "ProjectPBZ-Win64-Shipping.exe"}, def.process_aliases);
    EXPECT_TRUE(m_souls_over_ide.has_value());
    EXPECT_EQ(*m_souls_over_ide, std::string("影之刃零"));

    // 进程枚举只读自检
    const auto procs = EnumerateRunningProcessNames();
    EXPECT_TRUE(!procs.empty());

    // process_poll_ms=0 解析校验
    const auto zero_poll = ParseConfigString("[General]\nprocess_poll_ms=0\n");
    EXPECT_EQ(zero_poll.process_poll_ms, uint32_t(0));
}

void TestRemoteRulesMerge() {
    using namespace ts3steam;

    // 1. 验证默认 auto_update_rules 与 rules_url
    PluginConfig def = MakeTestConfig();
    EXPECT_EQ(def.auto_update_rules, true);
    EXPECT_EQ(
        def.rules_url,
        std::string("https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/rules.ini"));

    // 2. HTML 错误页应安全解析为空规则
    const RemoteRules bad = ParseRemoteRulesString("<html><body>404 Not Found</body></html>");
    EXPECT_TRUE(bad.IsEmpty());

    // 3. 云端 rules.ini 解析应忽略 [General] 并保留规则节
    const std::string remote_ini =
        "[General]\n"
        "enabled=false\n"
        "format={name}\n"
        "[IgnoreAppIds]\n"
        "999999=CloudTool\n"
        "[Aliases]\n"
        "730=CloudCS2\n"
        "888888=云端新游\n"
        "[ProcessAliases]\n"
        "Photoshop.exe=CloudPS\n"
        "NewGame.exe=新游戏\n";

    const RemoteRules parsed = ParseRemoteRulesString(remote_ini);
    EXPECT_TRUE(!parsed.IsEmpty());
    EXPECT_TRUE(parsed.ignore_app_ids.count(999999) == 1);
    EXPECT_EQ(parsed.aliases.at(730), std::string("CloudCS2"));
    EXPECT_EQ(parsed.aliases.at(888888), std::string("云端新游"));

    // 4. 合并验证：保留本地 [General] 与本地同名优先级，吸收云端新增条目
    const PluginConfig merged = MergeRemoteRules(def, parsed);
    EXPECT_EQ(merged.enabled, true);
    EXPECT_EQ(merged.format, std::string("[{game}]{name}"));
    EXPECT_TRUE(merged.ignore_app_ids.count(431960) == 1);
    EXPECT_TRUE(merged.ignore_app_ids.count(999999) == 1);
    EXPECT_EQ(merged.aliases.at(730), std::string("CS2"));      // 本地优先
    EXPECT_EQ(merged.aliases.at(888888), std::string("云端新游")); // 云端新增生效

    auto matched_ps = MatchRunningProcessAlias({"Photoshop.exe"}, merged.process_aliases);
    EXPECT_TRUE(matched_ps.has_value());
    EXPECT_EQ(*matched_ps, std::string("Ps")); // 本地优先，不被 CloudPS 覆盖

    auto matched_new = MatchRunningProcessAlias({"newgame.exe"}, merged.process_aliases);
    EXPECT_TRUE(matched_new.has_value());
    EXPECT_EQ(*matched_new, std::string("新游戏")); // 云端新增进程生效

    // 5. 校验仓库内的 GameStatus/rules.ini 文件格式合法且包含关键规则
    for (const auto& candidate : {
             std::filesystem::path("rules.ini"),
             std::filesystem::path("GameStatus/rules.ini"),
             std::filesystem::path("d:/Code/TSplugins/GameStatus/rules.ini")}) {
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec)) {
            const RemoteRules repo_rules = LoadRemoteRulesFile(candidate);
            EXPECT_TRUE(!repo_rules.IsEmpty());
            EXPECT_EQ(repo_rules.aliases.at(730), std::string("CS2"));
            EXPECT_EQ(repo_rules.aliases.at(2507950), std::string("三角洲"));
            EXPECT_EQ(repo_rules.aliases.at(774171), std::string("喵斯快跑"));
            EXPECT_EQ(repo_rules.aliases.at(977950), std::string("冰与火之舞"));
            EXPECT_EQ(repo_rules.aliases.at(960170), std::string("DJMAX"));
            EXPECT_EQ(repo_rules.aliases.at(1761390), std::string("歌姬计划"));
            auto osu = MatchRunningProcessAlias({"osu!.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(osu.has_value());
            EXPECT_EQ(*osu, std::string("osu!"));
            auto eft = MatchRunningProcessAlias({"EscapeFromTarkov.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(eft.has_value());
            EXPECT_EQ(*eft, std::string("塔科夫"));
            auto ak = MatchRunningProcessAlias({"Arknights.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(ak.has_value());
            EXPECT_EQ(*ak, std::string("明日方舟"));
            auto az = MatchRunningProcessAlias({"AzurPromilia.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(az.has_value());
            EXPECT_EQ(*az, std::string("蓝色星原"));
            for (const char* gta6_exe : {
                     "GTA6.exe",
                     "whiplash-nvidia.exe",
                     "victory.exe",
                     "game_scarlett_master.exe"}) {
                auto gta6 = MatchRunningProcessAlias({gta6_exe}, repo_rules.process_aliases);
                EXPECT_TRUE(gta6.has_value());
                EXPECT_EQ(*gta6, std::string("GTA6"));
            }
            for (const auto& [exe, expected] : {
                     std::pair{"bf3.exe", "战地3"},
                     std::pair{"bf4.exe", "战地4"},
                     std::pair{"bfh.exe", "战地:硬仗"},
                     std::pair{"bf1.exe", "战地1"},
                     std::pair{"bfv.exe", "战地5"},
                     std::pair{"BF2042.exe", "战地2042"},
                     std::pair{"bf6.exe", "战地6"}}) {
                auto bf = MatchRunningProcessAlias({exe}, repo_rules.process_aliases);
                EXPECT_TRUE(bf.has_value());
                EXPECT_EQ(*bf, std::string(expected));
            }
            for (const auto& [exe, expected] : {
                     std::pair{"devenv.exe", "VS"},
                     std::pair{"Code.exe", "VS Code"},
                     std::pair{"idea64.exe", "IDEA"},
                     std::pair{"Antigravity.exe", "Antigravity"},
                     std::pair{"Antigravity IDE.exe", "Antigravity IDE"},
                     std::pair{"codex.exe", "Codex"},
                     std::pair{"claude.exe", "Claude Code"},
                     std::pair{"Cursor.exe", "Cursor"},
                     std::pair{"Trae.exe", "Trae"},
                     std::pair{"Trae CN.exe", "Trae"},
                     std::pair{"WorkBuddy.exe", "WorkBuddy"},
                     std::pair{"WINWORD.EXE", "Word"},
                     std::pair{"POWERPNT.EXE", "PPT"},
                     std::pair{"EXCEL.EXE", "Excel"},
                     std::pair{"wpp.exe", "PPT"},
                     std::pair{"et.exe", "Excel"},
                     std::pair{"wps.exe", "Word"}}) {
                auto ide = MatchRunningProcessAlias({exe}, repo_rules.process_aliases);
                EXPECT_TRUE(ide.has_value());
                EXPECT_EQ(*ide, std::string(expected));
            }
            auto repo_ide_over_ai = MatchRunningProcessAlias(
                {"Antigravity.exe", "Code.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(repo_ide_over_ai.has_value());
            EXPECT_EQ(*repo_ide_over_ai, std::string("VS Code"));
            auto repo_ai_over_office = MatchRunningProcessAlias(
                {"WINWORD.EXE", "codex.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(repo_ai_over_office.has_value());
            EXPECT_EQ(*repo_ai_over_office, std::string("Codex"));
            auto df = MatchRunningProcessAlias(
                {"DeltaForceClient-Win64-Shipping.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(df.has_value());
            EXPECT_EQ(*df, std::string("三角洲"));
            EXPECT_EQ(repo_rules.aliases.at(570940), std::string("黑魂1"));
            EXPECT_EQ(repo_rules.aliases.at(335300), std::string("黑魂2"));
            EXPECT_EQ(repo_rules.aliases.at(374320), std::string("黑魂3"));
            EXPECT_EQ(repo_rules.aliases.at(1245620), std::string("法环"));
            EXPECT_EQ(repo_rules.aliases.at(2622380), std::string("法环:黑夜君临"));
            EXPECT_EQ(repo_rules.aliases.at(814380), std::string("只狼"));
            EXPECT_EQ(repo_rules.aliases.at(4115450), std::string("影之刃零"));
            EXPECT_EQ(repo_rules.aliases.at(1627720), std::string("匹诺曹"));
            EXPECT_EQ(repo_rules.aliases.at(2277560), std::string("明末:渊虚之羽"));
            EXPECT_EQ(repo_rules.aliases.at(3681010), std::string("仁王3"));
            EXPECT_EQ(repo_rules.aliases.at(1030300), std::string("丝之歌"));
            auto pbz = MatchRunningProcessAlias(
                {"ProjectPBZ-Win64-Shipping.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(pbz.has_value());
            EXPECT_EQ(*pbz, std::string("影之刃零"));
            auto er = MatchRunningProcessAlias(
                {"Code.exe", "eldenring.exe"}, repo_rules.process_aliases);
            EXPECT_TRUE(er.has_value());
            EXPECT_EQ(*er, std::string("法环"));
            break;
        }
    }
}

void TestIdleAway() {
    using namespace ts3steam;

    // 1. 配置默认与自定义解析
    PluginConfig def = MakeTestConfig();
    EXPECT_EQ(def.idle_away_enabled, true);
    EXPECT_EQ(def.idle_away_minutes, uint32_t(5));
    EXPECT_EQ(def.idle_away_text, std::string("离开"));

    const PluginConfig custom = ParseConfigString(
        "[General]\n"
        "idle_away_enabled=false\n"
        "idle_away_minutes=10\n"
        "idle_away_text=挂机中\n");
    EXPECT_EQ(custom.idle_away_enabled, false);
    EXPECT_EQ(custom.idle_away_minutes, uint32_t(10));
    EXPECT_EQ(custom.idle_away_text, std::string("挂机中"));

    // 2. IdleTracker：键鼠 + 手柄联合空闲检测
    constexpr uint64_t kFiveMinMs = 5ull * 60ull * 1000ull;
    IdleTracker tracker(1000);
    EXPECT_TRUE(!tracker.IsIdleAtLeast(1000, kFiveMinMs));

    // 4 分 59 秒时不触发
    tracker.Observe(1000 + kFiveMinMs - 1000, kFiveMinMs - 1000, false);
    EXPECT_TRUE(!tracker.IsIdleAtLeast(1000 + kFiveMinMs - 1000, kFiveMinMs));

    // 满 5 分钟前有手柄操作 -> 重置计时，不触发离开
    tracker.Observe(1000 + kFiveMinMs - 500, kFiveMinMs - 500, true);
    EXPECT_TRUE(!tracker.IsIdleAtLeast(1000 + kFiveMinMs, kFiveMinMs));

    // 手柄也无操作满 5 分钟 -> 触发离开
    const uint64_t idle_trigger_ts = 1000 + kFiveMinMs - 500 + kFiveMinMs;
    tracker.Observe(idle_trigger_ts, idle_trigger_ts - 1000, false);
    EXPECT_TRUE(tracker.IsIdleAtLeast(idle_trigger_ts, kFiveMinMs));

    // 键鼠重新操作 -> 立刻解除离开
    tracker.Observe(idle_trigger_ts + 3000, 200, false);
    EXPECT_TRUE(!tracker.IsIdleAtLeast(idle_trigger_ts + 3000, kFiveMinMs));

    // 再次满 5 分钟进入离开，然后靠手柄重新操作解除离开
    const uint64_t idle_again_ts = idle_trigger_ts + 3000 - 200 + kFiveMinMs;
    tracker.Observe(idle_again_ts, idle_again_ts - idle_trigger_ts, false);
    EXPECT_TRUE(tracker.IsIdleAtLeast(idle_again_ts, kFiveMinMs));
    tracker.Observe(idle_again_ts + 3000, kFiveMinMs + 5000, true);
    EXPECT_TRUE(!tracker.IsIdleAtLeast(idle_again_ts + 3000, kFiveMinMs));

    // 3. 离开优先状态切换验证：游戏中 -> 离开 -> 恢复游戏 -> 关游戏
    MockClientBridge bridge;
    bridge.active_schid = 1;
    bridge.servers[1] = {true, "张三"};
    StateController ctrl(bridge, def);

    ctrl.OnGameDetected(ActiveGame{1868140, "潜水员戴夫"});
    EXPECT_EQ(bridge.servers[1].nickname, std::string("[潜水员戴夫]张三"));

    ctrl.OnGameDetected(ActiveGame{0, def.idle_away_text});
    EXPECT_EQ(bridge.servers[1].nickname, std::string("[离开]张三"));

    ctrl.OnGameDetected(ActiveGame{1868140, "潜水员戴夫"});
    EXPECT_EQ(bridge.servers[1].nickname, std::string("[潜水员戴夫]张三"));

    ctrl.OnGameDetected(std::nullopt);
    EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
}

void TestLocalSteamReadOnlySmoke() {
    using namespace ts3steam;
    auto steam_path = SteamDetector::ReadSteamPathFromRegistry();
    if (!steam_path.has_value()) {
        std::cout << "[INFO] 本机未检测到 SteamPath 注册表，跳过本机 Steam 盘符自检。\n";
        return;
    }
    std::cout << "[INFO] 本机 Steam 根目录: " << steam_path->string() << "\n";
    if (auto name_10 = ResolveSteamGameNameFromDisk(10, *steam_path)) {
        std::cout << "[INFO] 解析到 AppID 10: " << *name_10 << "\n";
        EXPECT_EQ(*name_10, std::string("Counter-Strike"));
    }
    if (auto name_730 = ResolveSteamGameNameFromDisk(730, *steam_path)) {
        std::cout << "[INFO] 解析到 AppID 730: " << *name_730 << "\n";
        EXPECT_TRUE(!name_730->empty());
    }

    // 只读检验本机 appinfo.vdf 原生中文名解析
    if (auto cn_359550 = ResolveLocalizedNameFromAppInfoFile(359550, *steam_path)) {
        std::cout << "[INFO] appinfo.vdf AppID 359550 中文名: " << *cn_359550 << "\n";
        EXPECT_EQ(*cn_359550, std::string("彩虹六号：围攻"));
    }
    if (auto cn_1260320 = ResolveLocalizedNameFromAppInfoFile(1260320, *steam_path)) {
        std::cout << "[INFO] appinfo.vdf AppID 1260320 中文名: " << *cn_1260320 << "\n";
        EXPECT_EQ(*cn_1260320, std::string("猛兽派对"));
    }
    if (auto cn_1426210 = ResolveLocalizedNameFromAppInfoFile(1426210, *steam_path)) {
        std::cout << "[INFO] appinfo.vdf AppID 1426210 中文名: " << *cn_1426210 << "\n";
        EXPECT_EQ(*cn_1426210, std::string("双人成行"));
    }
    if (auto cn_632360 = ResolveLocalizedNameFromAppInfoFile(632360, *steam_path)) {
        std::cout << "[INFO] appinfo.vdf AppID 632360 中文名: " << *cn_632360 << "\n";
        EXPECT_EQ(*cn_632360, std::string("雨中冒险 2"));
    }
}

void TestAbSlotAndManifest() {
    using namespace ts3steam;

    // 1. CompareSemVer
    EXPECT_EQ(CompareSemVer("1.4.0", "1.5.0"), -1);
    EXPECT_EQ(CompareSemVer("1.2.0", "1.10.0"), -1);
    EXPECT_EQ(CompareSemVer("1.5.0", "v1.5.0"), 0);
    EXPECT_EQ(CompareSemVer("2.0.0", "1.9.9"), 1);
    EXPECT_EQ(CompareSemVer("1.5", "1.5.0"), 0);

    // 2. ComputeSha256Hex 标准测试向量
    EXPECT_EQ(
        ComputeSha256Hex(nullptr, 0),
        std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    const char abc[] = "abc";
    EXPECT_EQ(
        ComputeSha256Hex(reinterpret_cast<const uint8_t*>(abc), 3),
        std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    // 3. SlotState 序列化、解析与原子落盘
    const SlotState parsed_b = ParseSlotState("\xEF\xBB\xBF" "active=b\r\npending=true\r\nversion=1.5.0\r\n");
    EXPECT_TRUE(parsed_b.active == SlotId::B);
    EXPECT_EQ(parsed_b.pending, true);
    EXPECT_EQ(parsed_b.version, std::string("1.5.0"));
    EXPECT_EQ(OtherSlot(SlotId::A), SlotId::B);
    EXPECT_EQ(OtherSlot(SlotId::B), SlotId::A);

    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() / "ts3_ab_slot_unit_test";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    const std::filesystem::path state_path = temp_dir / "active_slot.ini";
    EXPECT_TRUE(SaveSlotStateFileAtomic(state_path, parsed_b));
    const SlotState loaded = LoadSlotStateFile(state_path);
    EXPECT_TRUE(loaded.active == SlotId::B);
    EXPECT_EQ(loaded.pending, true);
    EXPECT_EQ(loaded.version, std::string("1.5.0"));
    std::filesystem::remove_all(temp_dir, ec);

    // 4. DetectSelfSlot
    const auto slot_a = DetectSelfSlot(L"C:\\Plugins\\steam_game_status\\slot_a\\core_win64.dll");
    EXPECT_TRUE(slot_a.has_value());
    EXPECT_EQ(slot_a->current_slot, SlotId::A);
    EXPECT_EQ(slot_a->ab_root.filename().wstring(), std::wstring(L"steam_game_status"));

    const auto slot_b = DetectSelfSlot(L"C:\\Plugins\\steam_game_status\\slot_B\\core_win64.dll");
    EXPECT_TRUE(slot_b.has_value());
    EXPECT_EQ(slot_b->current_slot, SlotId::B);

    const auto non_slot = DetectSelfSlot(L"C:\\Plugins\\steam_game_status_win64.dll");
    EXPECT_TRUE(!non_slot.has_value());

    // 5. ParseCoreManifestJson
    const std::string valid_json =
        "{\n"
        "  \"version\": \"1.6.0\",\n"
        "  \"api_version\": 26,\n"
        "  \"url\": \"https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/release/core_win64.dll\",\n"
        "  \"sha256\": \"BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD\"\n"
        "}";
    const auto parsed_manifest = ParseCoreManifestJson(valid_json);
    EXPECT_TRUE(parsed_manifest.has_value());
    EXPECT_EQ(parsed_manifest->version, std::string("1.6.0"));
    EXPECT_EQ(parsed_manifest->api_version, 26);
    EXPECT_EQ(
        parsed_manifest->sha256,
        std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    EXPECT_TRUE(!ParseCoreManifestJson("{\"version\":\"1.0\",\"sha256\":\"123\"}").has_value());

    // 6. Config 对 auto_update_core / core_manifest_url 的默认与自定义解析
    const PluginConfig def = MakeTestConfig();
    EXPECT_EQ(def.auto_update_core, true);
    EXPECT_TRUE(!def.core_manifest_url.empty());
    const PluginConfig custom_upd = ParseConfigString(
        "[General]\n"
        "auto_update_core=false\n"
        "core_manifest_url=https://example.com/manifest.json\n");
    EXPECT_EQ(custom_upd.auto_update_core, false);
    EXPECT_EQ(custom_upd.core_manifest_url, std::string("https://example.com/manifest.json"));

    // 7. Release 产物一致性冒烟校验（manifest.json 与 core_win64.dll SHA-256 必须匹配）
    bool verified_release = false;
    for (const auto& rel_dir : {
             std::filesystem::path("release"),
             std::filesystem::path("GameStatus/release"),
             std::filesystem::path("d:/Code/TSplugins/GameStatus/release")}) {
        const std::filesystem::path manifest_path = rel_dir / "manifest.json";
        const std::filesystem::path dll_path = rel_dir / "core_win64.dll";
        if (std::filesystem::exists(manifest_path, ec) && std::filesystem::exists(dll_path, ec)) {
            std::ifstream ifs(manifest_path, std::ios::binary);
            std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            const auto rel_manifest = ParseCoreManifestJson(json);
            EXPECT_TRUE(rel_manifest.has_value());
            if (rel_manifest.has_value()) {
                EXPECT_EQ(rel_manifest->version, std::string("1.5.2"));
                EXPECT_EQ(rel_manifest->api_version, 26);
                const std::string actual_sha = ComputeFileSha256Hex(dll_path);
                EXPECT_EQ(actual_sha, rel_manifest->sha256);
                verified_release = true;
            }
            break;
        }
    }
    EXPECT_TRUE(verified_release);
}

} // namespace

void TestReconnectAndCrashRecovery() {
    using namespace ts3steam;

    // 1. StripFormattedGameTag 幂等剥离校验
    EXPECT_EQ(StripFormattedGameTag("[CS2]张三", "CS2", "[{game}]{name}"), std::string("张三"));
    EXPECT_EQ(StripFormattedGameTag("[CS2][CS2]张三", "CS2", "[{game}]{name}"), std::string("张三"));
    EXPECT_EQ(StripFormattedGameTag("[CS2]张三1", "CS2", "[{game}]{name}"), std::string("张三1"));
    EXPECT_EQ(StripFormattedGameTag("[VIP]张三", "CS2", "[{game}]{name}"), std::string("[VIP]张三"));
    EXPECT_EQ(StripFormattedGameTag("张三 - CS2", "CS2", "{name} - {game}"), std::string("张三"));

    PluginConfig cfg = MakeTestConfig();

    // 2. 掉线后以相同带前缀昵称自动重连 -> 不得叠写为 [CS2][CS2]张三
    {
        MockClientBridge bridge;
        bridge.active_schid = 1;
        bridge.servers[1] = {true, "张三"};
        StateController ctrl(bridge, cfg);

        ctrl.OnGameDetected(ActiveGame{730, "CS2"});
        EXPECT_EQ(bridge.servers[1].nickname, std::string("[CS2]张三"));

        bridge.servers[1].connected = false;
        ctrl.OnConnectStatusChanged(1, false);

        bridge.servers[1].connected = true;
        bridge.servers[1].nickname = "[CS2]张三";
        ctrl.OnConnectStatusChanged(1, true);
        EXPECT_EQ(bridge.servers[1].nickname, std::string("[CS2]张三"));

        ctrl.OnGameDetected(std::nullopt);
        EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
    }

    // 3. 掉线重连碰撞后缀 ([CS2]张三1) -> 保持 [CS2]张三1，切游戏变成 [黑魂3]张三1
    {
        MockClientBridge bridge;
        bridge.active_schid = 1;
        bridge.servers[1] = {true, "张三"};
        StateController ctrl(bridge, cfg);

        ctrl.OnGameDetected(ActiveGame{730, "CS2"});
        bridge.servers[1].connected = false;
        ctrl.OnConnectStatusChanged(1, false);

        bridge.servers[1].connected = true;
        bridge.servers[1].nickname = "[CS2]张三1";
        ctrl.OnConnectStatusChanged(1, true);
        EXPECT_EQ(bridge.servers[1].nickname, std::string("[CS2]张三1"));

        ctrl.OnGameDetected(ActiveGame{374320, "黑魂3"});
        EXPECT_EQ(bridge.servers[1].nickname, std::string("[黑魂3]张三1"));
    }

    // 4. 掉线期间切游戏 ([CS2]张三 -> 重连时运行 黑魂3) -> 变成 [黑魂3]张三，不能出现 [黑魂3][CS2]张三
    {
        MockClientBridge bridge;
        bridge.active_schid = 1;
        bridge.servers[1] = {true, "张三"};
        StateController ctrl(bridge, cfg);

        ctrl.OnGameDetected(ActiveGame{730, "CS2"});
        bridge.servers[1].connected = false;
        ctrl.OnConnectStatusChanged(1, false);

        ctrl.OnGameDetected(ActiveGame{374320, "黑魂3"});
        bridge.servers[1].connected = true;
        bridge.servers[1].nickname = "[CS2]张三";
        ctrl.OnConnectStatusChanged(1, true);
        EXPECT_EQ(bridge.servers[1].nickname, std::string("[黑魂3]张三"));

        ctrl.OnGameDetected(std::nullopt);
        EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
    }

    // 5. 掉线期间关闭游戏 -> 重连后自动恢复原昵称
    {
        MockClientBridge bridge;
        bridge.active_schid = 1;
        bridge.servers[1] = {true, "张三"};
        StateController ctrl(bridge, cfg);

        ctrl.OnGameDetected(ActiveGame{730, "CS2"});
        bridge.servers[1].connected = false;
        ctrl.OnConnectStatusChanged(1, false);

        ctrl.OnGameDetected(std::nullopt);
        bridge.servers[1].connected = true;
        bridge.servers[1].nickname = "[CS2]张三";
        ctrl.OnConnectStatusChanged(1, true);
        EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
    }

    // 6. TS3 闪退/重启（新建 StateController，依赖磁盘持久化）
    {
        MockClientBridge bridge;
        bridge.active_schid = 1;
        bridge.servers[1] = {true, "张三"};
        {
            StateController old_ctrl(bridge, cfg);
            old_ctrl.OnGameDetected(ActiveGame{730, "CS2"});
            EXPECT_TRUE(bridge.persisted_state.has_value());
        }

        // 重启后仍在玩 CS2 -> 维持 [CS2]张三，退出游戏恢复 张三
        {
            StateController restarted_ctrl(bridge, cfg);
            restarted_ctrl.OnGameDetected(ActiveGame{730, "CS2"});
            EXPECT_EQ(bridge.servers[1].nickname, std::string("[CS2]张三"));
            restarted_ctrl.OnGameDetected(std::nullopt);
            EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
        }

        // 重启前状态重新落盘，重启后切换为法环 -> [法环]张三
        bridge.servers[1].nickname = "[CS2]张三";
        bridge.persisted_state = PersistedNickState{"张三", "[CS2]张三"};
        {
            StateController restarted_ctrl(bridge, cfg);
            restarted_ctrl.OnGameDetected(ActiveGame{1245620, "法环"});
            EXPECT_EQ(bridge.servers[1].nickname, std::string("[法环]张三"));
            restarted_ctrl.OnGameDetected(std::nullopt);
            EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
        }

        // 重启前状态重新落盘，重启后未运行游戏 -> 自动清理为 张三
        bridge.servers[1].nickname = "[CS2]张三";
        bridge.persisted_state = PersistedNickState{"张三", "[CS2]张三"};
        {
            StateController restarted_ctrl(bridge, cfg);
            restarted_ctrl.OnGameDetected(std::nullopt);
            EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
            EXPECT_TRUE(!bridge.persisted_state.has_value());
        }
    }

    // 7. 即使无任何缓存与持久化，已叠写为 [CS2][CS2]张三 也能自愈恢复成 [CS2]张三
    {
        MockClientBridge bridge;
        bridge.active_schid = 1;
        bridge.servers[1] = {true, "[CS2][CS2]张三"};
        StateController ctrl(bridge, cfg);

        ctrl.OnGameDetected(ActiveGame{730, "CS2"});
        EXPECT_EQ(bridge.servers[1].nickname, std::string("[CS2]张三"));
    }
}

int main() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    TestUtf8Formatter();
    TestConfigParser();
    TestVdfAndAcfParser();
    TestStateControllerLifecycle();
    TestBinaryAppInfoParser();
    TestProcessDetector();
    TestRemoteRulesMerge();
    TestIdleAway();
    TestLocalSteamReadOnlySmoke();
    TestAbSlotAndManifest();
    TestReconnectAndCrashRecovery();

    std::cout << "单元测试汇总: PASS=" << g_passed << ", FAIL=" << g_failed << "\n";
    return g_failed == 0 ? 0 : 1;
}
