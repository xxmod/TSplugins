#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "audio_session.hpp"
#include "config.hpp"
#include "denoiser_engine.hpp"
#include "denoiser_manager.hpp"
#include "dsp_utils.hpp"

namespace {

int g_failed = 0;

void CheckImpl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++g_failed;
    }
}

#define CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

constexpr double kPi = 3.14159265358979323846;

double ComputeRmsInt16(const std::vector<int16_t>& buf, size_t start, size_t end) {
    if (end <= start || end > buf.size()) {
        return 0.0;
    }
    double sum_sq = 0.0;
    for (size_t i = start; i < end; ++i) {
        const double x = static_cast<double>(buf[i]) / 32768.0;
        sum_sq += x * x;
    }
    return std::sqrt(sum_sq / static_cast<double>(end - start));
}

double ComputeRmsFloat(const std::vector<float>& buf, size_t start, size_t end) {
    if (end <= start || end > buf.size()) {
        return 0.0;
    }
    double sum_sq = 0.0;
    for (size_t i = start; i < end; ++i) {
        sum_sq += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    }
    return std::sqrt(sum_sq / static_cast<double>(end - start));
}

class MockDenoiser final : public ts3denoise::IDenoiser {
public:
    explicit MockDenoiser(
        float scale = 0.5f,
        size_t frame_len = 480,
        std::shared_ptr<int> shared_resets = nullptr)
        : scale_(scale), frame_len_(frame_len), shared_resets_(std::move(shared_resets)) {}

    size_t FrameLength() const override { return frame_len_; }
    size_t SampleRate() const override { return 48000; }
    void SetAttenLimDb(float atten_lim_db) override { last_atten_lim_ = atten_lim_db; }
    void SetPostFilterBeta(float beta) override { last_beta_ = beta; }

    bool Reset() override {
        ++reset_count_;
        if (shared_resets_) {
            ++(*shared_resets_);
        }
        return true;
    }

    bool ProcessFrame(const float* input, float* output, float* out_lsnr) override {
        ++process_count_;
        for (size_t i = 0; i < frame_len_; ++i) {
            output[i] = input[i] * scale_;
        }
        if (out_lsnr) {
            *out_lsnr = 12.5f;
        }
        return true;
    }

    int reset_count_ = 0;
    int process_count_ = 0;
    float last_atten_lim_ = 0.0f;
    float last_beta_ = 0.0f;

private:
    float scale_ = 0.5f;
    size_t frame_len_ = 480;
    std::shared_ptr<int> shared_resets_;
};

class MockDenoiserFactory final : public ts3denoise::IDenoiserFactory {
public:
    explicit MockDenoiserFactory(float scale = 0.5f)
        : scale_(scale), total_resets_(std::make_shared<int>(0)) {}

    bool Warmup(std::string*) override { return true; }

    std::unique_ptr<ts3denoise::IDenoiser> Create(
        float atten_lim_db,
        float post_filter_beta,
        std::string*) override {
        auto d = std::make_unique<MockDenoiser>(scale_, 480, total_resets_);
        d->SetAttenLimDb(atten_lim_db);
        d->SetPostFilterBeta(post_filter_beta);
        ++created_count_;
        return d;
    }

    int TotalResets() const { return *total_resets_; }

    int created_count_ = 0;

private:
    float scale_ = 0.5f;
    std::shared_ptr<int> total_resets_;
};

void TestConfigRoundTripAndFaultTolerance() {
    std::cout << "Running TestConfigRoundTripAndFaultTolerance...\n";
    ts3denoise::PluginConfig cfg;
    cfg.global_enabled = false;
    cfg.default_atten_lim_db = 15.0f;
    cfg.default_post_filter_beta = 0.02f;
    cfg.default_highpass_80hz = false;
    cfg.default_makeup_gain_db = 3.0f;
    cfg.reset_after_silence_ms = 2200;
    cfg.capture.enabled = true;
    cfg.capture.atten_lim_db = 100.0f;
    cfg.capture.post_filter_beta = 0.01f;
    cfg.capture.highpass_80hz = false;
    cfg.capture.makeup_gain_db = 1.5f;

    ts3denoise::UserDenoiseRule r1;
    r1.remark = "阿强 (青轴\"键盘\"\\麦)";
    r1.enabled = true;
    r1.atten_lim_db = 100.0f;
    r1.post_filter_beta = 0.03f;
    r1.highpass_80hz = true;
    r1.makeup_gain_db = 2.5f;
    cfg.users["uid_abc+123="] = r1;

    ts3denoise::UserDenoiseRule r2;
    r2.remark = "老王";
    r2.enabled = false;
    r2.atten_lim_db = 15.0f;
    cfg.users["uid_xyz="] = r2;

    const auto tmp_dir = std::filesystem::temp_directory_path() / "ts3_user_denoiser_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    const auto cfg_path = tmp_dir / "user_denoiser.json";

    CHECK(ts3denoise::SaveConfigAtomic(cfg_path, cfg));
    bool loaded_ok = false;
    auto loaded = ts3denoise::LoadConfig(cfg_path, &loaded_ok);
    CHECK(loaded_ok);
    CHECK(loaded.global_enabled == false);
    CHECK(std::fabs(loaded.default_atten_lim_db - 15.0f) < 0.01f);
    CHECK(std::fabs(loaded.default_post_filter_beta - 0.02f) < 0.001f);
    CHECK(loaded.default_highpass_80hz == false);
    CHECK(std::fabs(loaded.default_makeup_gain_db - 3.0f) < 0.01f);
    CHECK(loaded.reset_after_silence_ms == 2200);
    CHECK(loaded.capture.enabled == true);
    CHECK(std::fabs(loaded.capture.atten_lim_db - 100.0f) < 0.01f);
    CHECK(std::fabs(loaded.capture.post_filter_beta - 0.01f) < 0.001f);
    CHECK(loaded.capture.highpass_80hz == false);
    CHECK(std::fabs(loaded.capture.makeup_gain_db - 1.5f) < 0.01f);
    CHECK(loaded.users.size() == 2);
    CHECK(loaded.users["uid_abc+123="].remark == r1.remark);
    CHECK(loaded.users["uid_abc+123="].enabled == true);
    CHECK(std::fabs(loaded.users["uid_abc+123="].atten_lim_db - 100.0f) < 0.01f);
    CHECK(loaded.users["uid_xyz="].enabled == false);

    // 未知字段容错（同时校验旧配置不含 capture 字段时默认关闭）
    bool ok_unknown = false;
    auto parsed_unknown = ts3denoise::ParseConfigJson(
        R"({"global_enabled": true, "extra_obj": {"a": [1, 2, true]}, "users": {"u1": {"remark": "hi", "unknown": 123}}})",
        &ok_unknown);
    CHECK(ok_unknown);
    CHECK(parsed_unknown.capture.enabled == false);
    CHECK(parsed_unknown.users.count("u1") == 1);

    // 损坏 JSON 容错
    bool ok_broken = true;
    auto parsed_broken = ts3denoise::ParseConfigJson("{bad json", &ok_broken);
    CHECK(!ok_broken);
    CHECK(parsed_broken.global_enabled == true);

    std::filesystem::remove_all(tmp_dir, ec);
}

void TestDspHighPassAndLimiter() {
    std::cout << "Running TestDspHighPassAndLimiter...\n";
    constexpr size_t kN = 4800; // 100ms
    ts3denoise::BiquadHighPass hpf(48000.0, 80.0);

    std::vector<float> low(kN);
    for (size_t i = 0; i < kN; ++i) {
        low[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 30.0 * static_cast<double>(i) / 48000.0));
    }
    const double low_in_rms = ComputeRmsFloat(low, 2400, kN);
    hpf.ProcessInPlace(low.data(), kN);
    const double low_out_rms = ComputeRmsFloat(low, 2400, kN);
    CHECK(low_out_rms < low_in_rms * 0.25);

    hpf.Reset();
    std::vector<float> voice(kN);
    for (size_t i = 0; i < kN; ++i) {
        voice[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / 48000.0));
    }
    const double voice_in_rms = ComputeRmsFloat(voice, 2400, kN);
    hpf.ProcessInPlace(voice.data(), kN);
    const double voice_out_rms = ComputeRmsFloat(voice, 2400, kN);
    CHECK(voice_out_rms > voice_in_rms * 0.95);

    std::vector<float> hot = {2.5f, -3.0f, 0.5f, std::numeric_limits<float>::quiet_NaN()};
    ts3denoise::ApplyGainAndSoftLimiter(hot.data(), hot.size(), 0.0f);
    CHECK(hot[0] <= 0.996f && hot[0] > 0.92f);
    CHECK(hot[1] >= -0.996f && hot[1] < -0.92f);
    CHECK(std::fabs(hot[2] - 0.5f) < 1e-5f);
    CHECK(hot[3] == 0.0f);
}

void TestAudioSessionFramingAndStereo() {
    std::cout << "Running TestAudioSessionFramingAndStereo...\n";

    // 1. 960 samples (20ms) 快速路径：零延迟且双声道相同时仅调 1 次左引擎
    {
        auto left = std::make_unique<MockDenoiser>(0.5f);
        auto right = std::make_unique<MockDenoiser>(0.5f);
        ts3denoise::PerClientAudioSession session(
            std::move(left), std::move(right), 25.0f, 0.0f, false, 0.0f);

        std::vector<int16_t> stereo_same(960 * 2, 10000);
        session.Process(stereo_same.data(), 960, 2);
        CHECK(session.LeftProcessCallsForTest() == 2);  // 960 / 480 = 2 frames
        CHECK(session.RightProcessCallsForTest() == 0); // 相同双声道跳过右声道推理
        CHECK(std::abs(stereo_same[0] - 5000) <= 2);
        CHECK(std::abs(stereo_same[1] - 5000) <= 2);

        // 真立体声：左右不同
        std::vector<int16_t> stereo_diff(480 * 2);
        for (size_t i = 0; i < 480; ++i) {
            stereo_diff[i * 2] = 8000;
            stereo_diff[i * 2 + 1] = -4000;
        }
        session.Process(stereo_diff.data(), 480, 2);
        CHECK(session.LeftProcessCallsForTest() == 3);
        CHECK(session.RightProcessCallsForTest() == 1);
        CHECK(std::abs(stereo_diff[0] - 4000) <= 2);
        CHECK(std::abs(stereo_diff[1] + 2000) <= 2);
    }

    // 2. 非 480 倍数帧长（320 samples）连续馈入对齐
    {
        auto left = std::make_unique<MockDenoiser>(0.5f);
        ts3denoise::PerClientAudioSession session(
            std::move(left), nullptr, 25.0f, 0.0f, false, 0.0f);

        std::vector<int16_t> chunk(320, 12000);
        session.Process(chunk.data(), 320, 1);
        CHECK(session.LeftProcessCallsForTest() == 0); // 不足 480，输出静音对齐

        std::fill(chunk.begin(), chunk.end(), int16_t{12000});
        session.Process(chunk.data(), 320, 1); // 累计 640 -> 处理 1 帧(480)
        CHECK(session.LeftProcessCallsForTest() == 1);
        // 第一个 320 输出块中后 320 个应该全为 6000（640 取 320 后队列前部已填充）
        CHECK(std::abs(chunk[319] - 6000) <= 2);

        session.Reset();
        std::fill(chunk.begin(), chunk.end(), int16_t{12000});
        session.Process(chunk.data(), 320, 1);
        CHECK(chunk[0] == 0);
    }
}

void TestManagerIsolationAndAutoReset() {
    std::cout << "Running TestManagerIsolationAndAutoReset...\n";
    auto factory = std::make_shared<MockDenoiserFactory>(0.5f);
    ts3denoise::PluginConfig cfg;
    cfg.reset_after_silence_ms = 1000;
    ts3denoise::DenoiserManager mgr(factory, {}, cfg);

    mgr.SetModelReady();
    mgr.RegisterOrUpdateClient(1, 10, "uid_noisy", "NoisyGuy");
    mgr.RegisterOrUpdateClient(1, 20, "uid_clean", "CleanGuy");

    bool enabled = false;
    CHECK(mgr.ToggleUserEnabled("uid_noisy", "NoisyGuy", &enabled));
    CHECK(enabled);
    CHECK(mgr.ActiveSlotCount() == 1);

    std::vector<int16_t> noisy(960, 10000);
    std::vector<int16_t> clean(960, 10000);
    // 确保开启后不开启 highpass，方便精确验证 scale=0.5
    bool hp = true;
    CHECK(mgr.ToggleUserHighpass("uid_noisy", "NoisyGuy", &hp));
    CHECK(!hp);

    mgr.ProcessPlaybackAudio(1, 10, noisy.data(), 960, 1);
    mgr.ProcessPlaybackAudio(1, 20, clean.data(), 960, 1);

    CHECK(std::abs(noisy[0] - 5000) <= 2);
    CHECK(clean[0] == 10000); // 未开启用户严格原样透传

    // 全局暂停
    bool global_on = true;
    mgr.ToggleGlobalEnabled(&global_on);
    CHECK(!global_on);
    std::fill(noisy.begin(), noisy.end(), int16_t{10000});
    mgr.ProcessPlaybackAudio(1, 10, noisy.data(), 960, 1);
    CHECK(noisy[0] == 10000);

    // 恢复并测试停顿自动重置与离开移除
    mgr.ToggleGlobalEnabled(&global_on);
    CHECK(global_on);

    const int resets_before = factory->TotalResets();
    // 短停顿 500ms (< 1000ms) 不触发 reset
    mgr.OnClientTalkStatusChanged(1, 10, false, 1000);
    mgr.OnClientTalkStatusChanged(1, 10, true, 1500);
    std::fill(noisy.begin(), noisy.end(), int16_t{10000});
    mgr.ProcessPlaybackAudio(1, 10, noisy.data(), 960, 1);
    CHECK(factory->TotalResets() == resets_before);

    // 长停顿 1500ms (>= 1000ms) 触发 reset
    mgr.OnClientTalkStatusChanged(1, 10, false, 1000);
    mgr.OnClientTalkStatusChanged(1, 10, true, 2500);
    std::fill(noisy.begin(), noisy.end(), int16_t{10000});
    mgr.ProcessPlaybackAudio(1, 10, noisy.data(), 960, 1);
    CHECK(factory->TotalResets() == resets_before + 1);

    mgr.RemoveClient(1, 10);
    CHECK(mgr.ActiveSlotCount() == 0);
    std::fill(noisy.begin(), noisy.end(), int16_t{10000});
    mgr.ProcessPlaybackAudio(1, 10, noisy.data(), 960, 1);
    CHECK(noisy[0] == 10000);

    // 本地麦克风输入降噪测试（默认关闭，开启后处理并支持停顿重置与全局暂停）
    std::vector<int16_t> mic(960, 10000);
    CHECK(!mgr.IsCaptureSlotActive());
    CHECK(!mgr.ProcessCaptureAudio(mic.data(), 960, 1));
    CHECK(mic[0] == 10000);

    bool cap_on = false;
    CHECK(mgr.ToggleCaptureEnabled(&cap_on));
    CHECK(cap_on);
    CHECK(mgr.IsCaptureSlotActive());
    bool cap_hp = true;
    CHECK(mgr.ToggleCaptureHighpass(&cap_hp));
    CHECK(!cap_hp);

    CHECK(mgr.ProcessCaptureAudio(mic.data(), 960, 1));
    CHECK(std::abs(mic[0] - 5000) <= 2);

    const int cap_resets_before = factory->TotalResets();
    mgr.OnSelfTalkStatusChanged(false, 1000);
    mgr.OnSelfTalkStatusChanged(true, 2500);
    std::fill(mic.begin(), mic.end(), int16_t{10000});
    CHECK(mgr.ProcessCaptureAudio(mic.data(), 960, 1));
    CHECK(factory->TotalResets() == cap_resets_before + 1);

    mgr.ToggleGlobalEnabled(&global_on);
    CHECK(!global_on);
    std::fill(mic.begin(), mic.end(), int16_t{10000});
    CHECK(!mgr.ProcessCaptureAudio(mic.data(), 960, 1));
    CHECK(mic[0] == 10000);
}

void TestRealDeepFilterNet3EndToEnd() {
    std::cout << "Running TestRealDeepFilterNet3EndToEnd...\n";
    ts3denoise::DeepFilterNetFactory factory;
    std::string err;
    const auto t_warm0 = std::chrono::steady_clock::now();
    const bool warm_ok = factory.Warmup(&err);
    const auto t_warm1 = std::chrono::steady_clock::now();
    if (!warm_ok) {
        std::cerr << "Warmup error: " << err << "\n";
    }
    CHECK(warm_ok);
    const double warm_ms =
        std::chrono::duration<double, std::milli>(t_warm1 - t_warm0).count();
    std::cout << "  DeepFilterNet3 Warmup elapsed: " << warm_ms << " ms\n";

    auto eng_strong = factory.Create(100.0f, 0.0f, &err);
    auto eng_light = factory.Create(15.0f, 0.0f, &err);
    CHECK(eng_strong != nullptr);
    CHECK(eng_light != nullptr);
    if (!eng_strong || !eng_light) {
        return;
    }
    CHECK(eng_strong->FrameLength() == 480);
    CHECK(eng_strong->SampleRate() == 48000);

    // 构造 1.5 秒 (72000 samples = 75 个 20ms TS3 音频包) 的纯宽带白噪声（模拟持续底噪/风扇噪）
    constexpr size_t kTotalSamples = 72000;
    std::vector<int16_t> noise_strong(kTotalSamples);
    uint32_t rng = 0x12345678u;
    auto next_uniform = [&rng]() -> double {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return (static_cast<double>(rng & 0xFFFFu) / 32768.0) - 1.0;
    };
    for (size_t i = 0; i < kTotalSamples; ++i) {
        const double val = 0.08 * next_uniform();
        noise_strong[i] = static_cast<int16_t>(std::lround(val * 32768.0));
    }
    std::vector<int16_t> noise_light = noise_strong;

    const double input_noise_rms = ComputeRmsInt16(noise_strong, 24000, kTotalSamples);

    ts3denoise::PerClientAudioSession sess_strong(
        std::move(eng_strong), nullptr, 100.0f, 0.0f, true, 0.0f);
    ts3denoise::PerClientAudioSession sess_light(
        std::move(eng_light), nullptr, 15.0f, 0.0f, true, 0.0f);

    const auto t0 = std::chrono::steady_clock::now();
    for (size_t off = 0; off < kTotalSamples; off += 960) {
        sess_strong.Process(noise_strong.data() + off, 960, 1);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double avg_per_10ms_frame = total_ms / (static_cast<double>(kTotalSamples) / 480.0);
    std::cout << "  Real DFN3 avg per 10ms frame: " << avg_per_10ms_frame << " ms\n";
    CHECK(avg_per_10ms_frame < 8.0); // 实时预算 10ms，需明显低于预算

    for (size_t off = 0; off < kTotalSamples; off += 960) {
        sess_light.Process(noise_light.data() + off, 960, 1);
    }

    const double out_strong_rms = ComputeRmsInt16(noise_strong, 24000, kTotalSamples);
    const double out_light_rms = ComputeRmsInt16(noise_light, 24000, kTotalSamples);
    const double reduction_db = 20.0 * std::log10((input_noise_rms + 1e-9) / (out_strong_rms + 1e-9));
    std::cout << "  Noise RMS: in=" << input_noise_rms
              << " strong_out=" << out_strong_rms
              << " light_out=" << out_light_rms
              << " reduction=" << reduction_db << " dB\n";

    CHECK(reduction_db > 10.0);
    CHECK(out_light_rms > out_strong_rms);

    // 再测试带音节包络与基频变化的模拟语音 + 噪声混合信号：确认有效保留动态人声并抑制静音段底噪
    auto eng_voice = factory.Create(25.0f, 0.0f, &err);
    CHECK(eng_voice != nullptr);
    if (eng_voice) {
        ts3denoise::PerClientAudioSession sess_voice(
            std::move(eng_voice), nullptr, 25.0f, 0.0f, true, 0.0f);
        std::vector<int16_t> mixed(kTotalSamples);
        double phase = 0.0;
        for (size_t i = 0; i < kTotalSamples; ++i) {
            const double t = static_cast<double>(i) / 48000.0;
            // 前 0.5s 仅噪声，0.5s~1.3s 为带音节包络与基频滑动的模拟语音，1.3s~1.5s 仅噪声
            double env = 0.0;
            if (t >= 0.5 && t < 1.3) {
                const double syll = std::sin(kPi * (t - 0.5) / 0.2);
                env = std::max(0.0, syll * syll);
            }
            const double f0 = 155.0 + 45.0 * std::sin(2.0 * kPi * 2.5 * t);
            phase += 2.0 * kPi * f0 / 48000.0;
            const double speech_like = env * (
                0.24 * std::sin(phase) +
                0.18 * std::sin(2.0 * phase) +
                0.10 * std::sin(3.0 * phase) +
                0.06 * std::sin(5.0 * phase));
            const double n = 0.025 * next_uniform();
            mixed[i] = static_cast<int16_t>(std::lround((speech_like + n) * 32768.0));
        }
        for (size_t off = 0; off < kTotalSamples; off += 960) {
            sess_voice.Process(mixed.data() + off, 960, 1);
        }
        const double active_speech_rms = ComputeRmsInt16(mixed, 24000, 62400);
        const double silent_tail_rms = ComputeRmsInt16(mixed, 64800, kTotalSamples);
        std::cout << "  Speech+noise active RMS: " << active_speech_rms
                  << ", tail silence RMS: " << silent_tail_rms << "\n";
        CHECK(active_speech_rms > 0.05);
        CHECK(active_speech_rms > silent_tail_rms * 5.0);
    }

    // 通过 DenoiserManager::ProcessCaptureAudio 验证真实 DFN3 本地麦克风采集路径
    {
        auto df_factory = std::make_shared<ts3denoise::DeepFilterNetFactory>();
        ts3denoise::PluginConfig mgr_cfg;
        mgr_cfg.capture.enabled = true;
        mgr_cfg.capture.atten_lim_db = 100.0f;
        mgr_cfg.capture.highpass_80hz = true;
        ts3denoise::DenoiserManager mgr(df_factory, {}, mgr_cfg);
        mgr.SetModelReady();
        CHECK(mgr.IsCaptureSlotActive());

        std::vector<int16_t> cap_noise(kTotalSamples);
        for (size_t i = 0; i < kTotalSamples; ++i) {
            cap_noise[i] = static_cast<int16_t>(std::lround(0.08 * next_uniform() * 32768.0));
        }
        const double cap_in_rms = ComputeRmsInt16(cap_noise, 24000, kTotalSamples);
        for (size_t off = 0; off < kTotalSamples; off += 960) {
            CHECK(mgr.ProcessCaptureAudio(cap_noise.data() + off, 960, 1));
        }
        const double cap_out_rms = ComputeRmsInt16(cap_noise, 24000, kTotalSamples);
        const double cap_red_db = 20.0 * std::log10((cap_in_rms + 1e-9) / (cap_out_rms + 1e-9));
        std::cout << "  Real DFN3 capture path noise reduction: " << cap_red_db << " dB\n";
        CHECK(cap_red_db > 10.0);
    }
}

} // namespace

int main() {
    TestConfigRoundTripAndFaultTolerance();
    TestDspHighPassAndLimiter();
    TestAudioSessionFramingAndStereo();
    TestManagerIsolationAndAutoReset();
    TestRealDeepFilterNet3EndToEnd();

    if (g_failed == 0) {
        std::cout << "ALL TESTS PASSED.\n";
        return 0;
    }
    std::cerr << g_failed << " TEST(S) FAILED.\n";
    return 1;
}
