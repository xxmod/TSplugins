#include "config.hpp"
#include "nickname_formatter.hpp"
#include "state_controller.hpp"
#include "steam_detector.hpp"

#include <cstdlib>
#include <filesystem>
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

    // 刚好 30 字符不截断
    auto exact = FormatGameNickname("Player", "Counter-Strike 2", " - ", 30, false);
    EXPECT_TRUE(exact.has_value());
    EXPECT_EQ(*exact, std::string("Player - Counter-Strike 2"));
    EXPECT_EQ(CountUtf8CodePoints(*exact), size_t(25));

    // 超长截断（保留原名，按中文码点边界截断游戏名）
    auto trunc = FormatGameNickname("小明同学", "赛博朋克2077：往日之影终极典藏版", " - ", 15, false);
    EXPECT_TRUE(trunc.has_value());
    EXPECT_TRUE(IsValidUtf8(*trunc));
    EXPECT_EQ(CountUtf8CodePoints(*trunc), size_t(15));
    EXPECT_EQ(*trunc, std::string("小明同学 - 赛博朋克2077"));

    // 启用省略号
    auto ellipsis = FormatGameNickname("小明同学", "赛博朋克2077：往日之影", " - ", 15, true);
    EXPECT_TRUE(ellipsis.has_value());
    EXPECT_TRUE(IsValidUtf8(*ellipsis));
    EXPECT_EQ(CountUtf8CodePoints(*ellipsis), size_t(15));
    EXPECT_EQ(*ellipsis, std::string("小明同学 - 赛博朋克207…"));

    // 仅剩 1 个字符空间时仍保留完整原名并拼接 1 个字符
    auto one_char = FormatGameNickname("012345678901234567890", "CS2", " - ", 25, true);
    EXPECT_TRUE(one_char.has_value());
    EXPECT_EQ(*one_char, std::string("012345678901234567890 - C"));

    // 原昵称占满空间时放弃修改 (23 + 3 = 26 > 25)
    auto no_room = FormatGameNickname("这是一个超级无敌长的测试原昵称啊啊啊啊啊啊啊啊", "CS2", " - ", 25, false);
    EXPECT_TRUE(!no_room.has_value());
}

void TestConfigParser() {
    using namespace ts3steam;

    const std::string ini =
        "\xEF\xBB\xBF" // UTF-8 BOM
        "; 注释\n"
        "[General]\r\n"
        "enabled=false\r\n"
        "separator= | \r\n"
        "max_length=28\r\n"
        "truncate_ellipsis=true\r\n"
        "debounce_ms=500\r\n"
        "fallback_unknown_app=true\r\n"
        "[IgnoreAppIds]\r\n"
        "431960=Wallpaper Engine\r\n"
        "993090\r\n"
        "[Aliases]\r\n"
        "730 = CS2\r\n"
        "2358720 = 黑神话:悟空\r\n";

    PluginConfig cfg = ParseConfigString(ini);
    EXPECT_EQ(cfg.enabled, false);
    EXPECT_EQ(cfg.separator, std::string(" | "));
    EXPECT_EQ(cfg.max_length, size_t(28));
    EXPECT_EQ(cfg.truncate_ellipsis, true);
    EXPECT_EQ(cfg.debounce_ms, uint32_t(500));
    EXPECT_EQ(cfg.fallback_unknown_app, true);
    EXPECT_TRUE(cfg.ignore_app_ids.count(431960) == 1);
    EXPECT_TRUE(cfg.ignore_app_ids.count(993090) == 1);
    EXPECT_EQ(cfg.aliases[730], std::string("CS2"));
    EXPECT_EQ(cfg.aliases[2358720], std::string("黑神话:悟空"));

    // 验证默认模板中的 separator= - 保留前后空格及常用简称/忽略项
    PluginConfig def = MakeTestConfig();
    EXPECT_EQ(def.enabled, true);
    EXPECT_EQ(def.separator, std::string(" - "));
    EXPECT_EQ(def.max_length, size_t(30));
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
    EXPECT_EQ(bridge.servers[1].nickname, std::string("张三 - CS2"));
    EXPECT_EQ(bridge.servers[2].nickname, std::string("ZhangSan"));

    // 2. 切换游戏 A -> 游戏 B：绝不叠加后缀
    ctrl.OnGameDetected(ActiveGame{570, "Dota 2"});
    EXPECT_EQ(bridge.servers[1].nickname, std::string("张三 - Dota 2"));

    // 3. 玩游戏期间切换服务器标签页 1 -> 2：先恢复 1，再修改 2
    bridge.active_schid = 2;
    ctrl.OnActiveServerChanged(2);
    EXPECT_EQ(bridge.servers[1].nickname, std::string("张三"));
    EXPECT_EQ(bridge.servers[2].nickname, std::string("ZhangSan - Dota 2"));

    // 4. 关闭游戏 -> 恢复标签页 2
    ctrl.OnGameDetected(std::nullopt);
    EXPECT_EQ(bridge.servers[2].nickname, std::string("ZhangSan"));

    // 5. 玩游戏期间用户手动改名 -> 不被覆盖，关闭游戏也不强行改回旧名
    ctrl.OnGameDetected(ActiveGame{730, "CS2"});
    EXPECT_EQ(bridge.servers[2].nickname, std::string("ZhangSan - CS2"));
    bridge.servers[2].nickname = "手工新名字";
    ctrl.OnSelfNicknameUpdated(2, "手工新名字");
    ctrl.OnGameDetected(std::nullopt);
    EXPECT_EQ(bridge.servers[2].nickname, std::string("手工新名字"));

    // 6. 玩着游戏时连接上新的激活标签页 -> 自动加上后缀
    bridge.servers[3] = {false, "Player3"};
    bridge.active_schid = 3;
    ctrl.OnActiveServerChanged(3);
    ctrl.OnGameDetected(ActiveGame{1172470, "Apex"});
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3")); // 未连上不改
    bridge.servers[3].connected = true;
    ctrl.OnConnectStatusChanged(3, true);
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3 - Apex"));

    // 7. 暂停开关 -> 立即恢复原名；重新启用 -> 立即应用
    ctrl.SetEnabled(false);
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3"));
    ctrl.SetEnabled(true);
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3 - Apex"));

    // 8. 热重载配置（更改简称 & 忽略列表）
    PluginConfig new_cfg = MakeTestConfig();
    new_cfg.aliases[1172470] = "Apex Legends";
    ctrl.ReloadConfig(new_cfg, ActiveGame{1172470, "Apex Legends"});
    EXPECT_EQ(bridge.servers[3].nickname, std::string("Player3 - Apex Legends"));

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
}

} // namespace

int main() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    TestUtf8Formatter();
    TestConfigParser();
    TestVdfAndAcfParser();
    TestStateControllerLifecycle();
    TestLocalSteamReadOnlySmoke();

    std::cout << "单元测试汇总: PASS=" << g_passed << ", FAIL=" << g_failed << "\n";
    return g_failed == 0 ? 0 : 1;
}
