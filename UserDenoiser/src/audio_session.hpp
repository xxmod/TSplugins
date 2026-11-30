#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "denoiser_engine.hpp"
#include "dsp_utils.hpp"

namespace ts3denoise {

class PerClientAudioSession {
public:
    static constexpr size_t kMaxFrameLen = 960;
    static constexpr size_t kRingCapacity = 4096;
    static constexpr size_t kMaxChunkSamples = 4096;

    PerClientAudioSession(
        std::unique_ptr<IDenoiser> left_engine,
        std::unique_ptr<IDenoiser> right_engine,
        float atten_lim_db,
        float post_filter_beta,
        bool highpass_80hz,
        float makeup_gain_db);

    void UpdateParams(
        float atten_lim_db,
        float post_filter_beta,
        bool highpass_80hz,
        float makeup_gain_db);

    void Reset();

    void Process(int16_t* samples, int sample_count, int channels);

    bool NeedsStereoEngine() const;
    bool HasRightEngine() const;
    void AttachRightEngine(std::unique_ptr<IDenoiser> right_engine);

    size_t LeftProcessCallsForTest() const { return left_calls_; }
    size_t RightProcessCallsForTest() const { return right_calls_; }
    float LastLsnr() const { return last_lsnr_; }

private:
    class FixedRingBuffer {
    public:
        void Clear();
        size_t Available() const { return count_; }
        size_t FreeSpace() const { return kRingCapacity - count_; }
        void Push(const float* data, size_t n);
        void Pop(float* out, size_t n);
        void PopZeroPaddedFront(float* out, size_t n);

    private:
        std::array<float, kRingCapacity> buf_{};
        size_t head_ = 0;
        size_t tail_ = 0;
        size_t count_ = 0;
    };

    void ProcessMonoChunk(int16_t* samples, size_t count, bool duplicate_to_stereo);
    void ProcessStereoChunk(int16_t* samples, size_t count);
    void ProcessChannelBuffered(
        size_t ch_idx,
        IDenoiser& engine,
        const float* in_samples,
        float* out_samples,
        size_t count,
        size_t& call_counter);
    void RunSingleFramePipeline(
        size_t ch_idx,
        IDenoiser& engine,
        const float* in_frame,
        float* out_frame,
        size_t& call_counter);

    std::unique_ptr<IDenoiser> engines_[2];
    BiquadHighPass hpf_[2];
    FixedRingBuffer in_ring_[2];
    FixedRingBuffer out_ring_[2];

    std::array<float, kMaxChunkSamples> scratch_l_{};
    std::array<float, kMaxChunkSamples> scratch_r_{};
    std::array<float, kMaxChunkSamples> scratch_out_l_{};
    std::array<float, kMaxChunkSamples> scratch_out_r_{};
    std::array<float, kMaxFrameLen> frame_in_{};
    std::array<float, kMaxFrameLen> frame_out_{};

    size_t frame_len_ = 480;
    float atten_lim_db_ = 25.0f;
    float post_filter_beta_ = 0.0f;
    bool highpass_80hz_ = true;
    float makeup_gain_db_ = 0.0f;
    float last_lsnr_ = 0.0f;

    std::atomic<bool> need_stereo_engine_{false};
    size_t left_calls_ = 0;
    size_t right_calls_ = 0;
};

} // namespace ts3denoise
