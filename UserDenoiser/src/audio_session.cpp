#include "audio_session.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ts3denoise {

void PerClientAudioSession::FixedRingBuffer::Clear() {
    head_ = 0;
    tail_ = 0;
    count_ = 0;
}

void PerClientAudioSession::FixedRingBuffer::Push(const float* data, size_t n) {
    if (!data || n == 0) {
        return;
    }
    if (n >= kRingCapacity) {
        data += (n - kRingCapacity);
        n = kRingCapacity;
        Clear();
    } else if (n > FreeSpace()) {
        const size_t drop = n - FreeSpace();
        head_ = (head_ + drop) % kRingCapacity;
        count_ -= drop;
    }

    const size_t first = std::min(n, kRingCapacity - tail_);
    std::memcpy(buf_.data() + tail_, data, first * sizeof(float));
    if (n > first) {
        std::memcpy(buf_.data(), data + first, (n - first) * sizeof(float));
    }
    tail_ = (tail_ + n) % kRingCapacity;
    count_ += n;
}

void PerClientAudioSession::FixedRingBuffer::Pop(float* out, size_t n) {
    const size_t take = std::min(n, count_);
    if (take > 0 && out) {
        const size_t first = std::min(take, kRingCapacity - head_);
        std::memcpy(out, buf_.data() + head_, first * sizeof(float));
        if (take > first) {
            std::memcpy(out + first, buf_.data(), (take - first) * sizeof(float));
        }
    }
    head_ = (head_ + take) % kRingCapacity;
    count_ -= take;
    if (out && take < n) {
        std::fill(out + take, out + n, 0.0f);
    }
}

void PerClientAudioSession::FixedRingBuffer::PopZeroPaddedFront(float* out, size_t n) {
    if (!out || n == 0) {
        return;
    }
    if (count_ >= n) {
        Pop(out, n);
        return;
    }
    const size_t zeros = n - count_;
    std::fill(out, out + zeros, 0.0f);
    if (count_ > 0) {
        Pop(out + zeros, count_);
    }
}

PerClientAudioSession::PerClientAudioSession(
    std::unique_ptr<IDenoiser> left_engine,
    std::unique_ptr<IDenoiser> right_engine,
    float atten_lim_db,
    float post_filter_beta,
    bool highpass_80hz,
    float makeup_gain_db)
    : atten_lim_db_(atten_lim_db),
      post_filter_beta_(post_filter_beta),
      highpass_80hz_(highpass_80hz),
      makeup_gain_db_(makeup_gain_db) {
    engines_[0] = std::move(left_engine);
    engines_[1] = std::move(right_engine);
    if (engines_[0]) {
        frame_len_ = std::min(kMaxFrameLen, std::max<size_t>(1, engines_[0]->FrameLength()));
        const double sr = static_cast<double>(std::max<size_t>(8000, engines_[0]->SampleRate()));
        hpf_[0].Configure(sr, 80.0);
        hpf_[1].Configure(sr, 80.0);
        engines_[0]->SetAttenLimDb(atten_lim_db_);
        engines_[0]->SetPostFilterBeta(post_filter_beta_);
    }
    if (engines_[1]) {
        engines_[1]->SetAttenLimDb(atten_lim_db_);
        engines_[1]->SetPostFilterBeta(post_filter_beta_);
    }
}

void PerClientAudioSession::UpdateParams(
    float atten_lim_db,
    float post_filter_beta,
    bool highpass_80hz,
    float makeup_gain_db) {
    if (std::fabs(atten_lim_db - atten_lim_db_) > 0.01f) {
        atten_lim_db_ = atten_lim_db;
        if (engines_[0]) {
            engines_[0]->SetAttenLimDb(atten_lim_db_);
        }
        if (engines_[1]) {
            engines_[1]->SetAttenLimDb(atten_lim_db_);
        }
    }
    if (std::fabs(post_filter_beta - post_filter_beta_) > 1e-4f) {
        post_filter_beta_ = post_filter_beta;
        if (engines_[0]) {
            engines_[0]->SetPostFilterBeta(post_filter_beta_);
        }
        if (engines_[1]) {
            engines_[1]->SetPostFilterBeta(post_filter_beta_);
        }
    }
    if (highpass_80hz != highpass_80hz_) {
        highpass_80hz_ = highpass_80hz;
        if (highpass_80hz_) {
            hpf_[0].Reset();
            hpf_[1].Reset();
        }
    }
    makeup_gain_db_ = makeup_gain_db;
}

void PerClientAudioSession::Reset() {
    in_ring_[0].Clear();
    in_ring_[1].Clear();
    out_ring_[0].Clear();
    out_ring_[1].Clear();
    hpf_[0].Reset();
    hpf_[1].Reset();
    if (engines_[0]) {
        engines_[0]->Reset();
    }
    if (engines_[1]) {
        engines_[1]->Reset();
    }
}

bool PerClientAudioSession::NeedsStereoEngine() const {
    return need_stereo_engine_.load(std::memory_order_relaxed);
}

bool PerClientAudioSession::HasRightEngine() const {
    return engines_[1] != nullptr;
}

void PerClientAudioSession::AttachRightEngine(std::unique_ptr<IDenoiser> right_engine) {
    if (!right_engine) {
        return;
    }
    right_engine->SetAttenLimDb(atten_lim_db_);
    right_engine->SetPostFilterBeta(post_filter_beta_);
    engines_[1] = std::move(right_engine);
    in_ring_[1].Clear();
    out_ring_[1].Clear();
    hpf_[1].Reset();
    need_stereo_engine_.store(false, std::memory_order_relaxed);
}

void PerClientAudioSession::RunSingleFramePipeline(
    size_t ch_idx,
    IDenoiser& engine,
    const float* in_frame,
    float* out_frame,
    size_t& call_counter) {
    std::memcpy(frame_in_.data(), in_frame, frame_len_ * sizeof(float));
    if (highpass_80hz_) {
        hpf_[ch_idx].ProcessInPlace(frame_in_.data(), frame_len_);
    }
    float lsnr = 0.0f;
    if (!engine.ProcessFrame(frame_in_.data(), frame_out_.data(), &lsnr)) {
        std::memcpy(out_frame, frame_in_.data(), frame_len_ * sizeof(float));
    } else {
        last_lsnr_ = lsnr;
        std::memcpy(out_frame, frame_out_.data(), frame_len_ * sizeof(float));
    }
    ++call_counter;
    ApplyGainAndSoftLimiter(out_frame, frame_len_, makeup_gain_db_);
}

void PerClientAudioSession::ProcessChannelBuffered(
    size_t ch_idx,
    IDenoiser& engine,
    const float* in_samples,
    float* out_samples,
    size_t count,
    size_t& call_counter) {
    if (in_ring_[ch_idx].Available() == 0 &&
        out_ring_[ch_idx].Available() == 0 &&
        (count % frame_len_ == 0)) {
        for (size_t offset = 0; offset < count; offset += frame_len_) {
            RunSingleFramePipeline(
                ch_idx, engine, in_samples + offset, out_samples + offset, call_counter);
        }
        return;
    }

    in_ring_[ch_idx].Push(in_samples, count);
    while (in_ring_[ch_idx].Available() >= frame_len_) {
        in_ring_[ch_idx].Pop(frame_in_.data(), frame_len_);
        RunSingleFramePipeline(ch_idx, engine, frame_in_.data(), frame_out_.data(), call_counter);
        out_ring_[ch_idx].Push(frame_out_.data(), frame_len_);
    }
    out_ring_[ch_idx].PopZeroPaddedFront(out_samples, count);
}

void PerClientAudioSession::ProcessMonoChunk(
    int16_t* samples,
    size_t count,
    bool duplicate_to_stereo) {
    if (!engines_[0] || count == 0) {
        return;
    }
    if (!duplicate_to_stereo) {
        Int16ToFloat(samples, scratch_l_.data(), count);
        ProcessChannelBuffered(
            0, *engines_[0], scratch_l_.data(), scratch_out_l_.data(), count, left_calls_);
        FloatToInt16(scratch_out_l_.data(), samples, count);
        return;
    }

    constexpr float kScale = 1.0f / 32768.0f;
    for (size_t i = 0; i < count; ++i) {
        scratch_l_[i] = static_cast<float>(samples[i * 2]) * kScale;
    }
    ProcessChannelBuffered(
        0, *engines_[0], scratch_l_.data(), scratch_out_l_.data(), count, left_calls_);
    for (size_t i = 0; i < count; ++i) {
        float v = scratch_out_l_[i];
        int16_t s16 = 0;
        if (std::isfinite(v)) {
            long scaled = std::lround(v * 32768.0f);
            scaled = std::max(-32768L, std::min(32767L, scaled));
            s16 = static_cast<int16_t>(scaled);
        }
        samples[i * 2] = s16;
        samples[i * 2 + 1] = s16;
    }
}

void PerClientAudioSession::ProcessStereoChunk(int16_t* samples, size_t count) {
    if (!engines_[0] || count == 0) {
        return;
    }

    bool channels_identical = true;
    for (size_t i = 0; i < count; ++i) {
        if (samples[i * 2] != samples[i * 2 + 1]) {
            channels_identical = false;
            break;
        }
    }

    if (channels_identical) {
        ProcessMonoChunk(samples, count, true);
        return;
    }

    constexpr float kScale = 1.0f / 32768.0f;
    if (!engines_[1]) {
        need_stereo_engine_.store(true, std::memory_order_relaxed);
        for (size_t i = 0; i < count; ++i) {
            const float l = static_cast<float>(samples[i * 2]) * kScale;
            const float r = static_cast<float>(samples[i * 2 + 1]) * kScale;
            scratch_l_[i] = 0.5f * (l + r);
        }
        ProcessChannelBuffered(
            0, *engines_[0], scratch_l_.data(), scratch_out_l_.data(), count, left_calls_);
        for (size_t i = 0; i < count; ++i) {
            float v = scratch_out_l_[i];
            int16_t s16 = 0;
            if (std::isfinite(v)) {
                long scaled = std::lround(v * 32768.0f);
                scaled = std::max(-32768L, std::min(32767L, scaled));
                s16 = static_cast<int16_t>(scaled);
            }
            samples[i * 2] = s16;
            samples[i * 2 + 1] = s16;
        }
        return;
    }

    for (size_t i = 0; i < count; ++i) {
        scratch_l_[i] = static_cast<float>(samples[i * 2]) * kScale;
        scratch_r_[i] = static_cast<float>(samples[i * 2 + 1]) * kScale;
    }
    ProcessChannelBuffered(
        0, *engines_[0], scratch_l_.data(), scratch_out_l_.data(), count, left_calls_);
    ProcessChannelBuffered(
        1, *engines_[1], scratch_r_.data(), scratch_out_r_.data(), count, right_calls_);

    for (size_t i = 0; i < count; ++i) {
        const float lv = scratch_out_l_[i];
        const float rv = scratch_out_r_[i];
        int16_t ls16 = 0;
        int16_t rs16 = 0;
        if (std::isfinite(lv)) {
            long scaled = std::lround(lv * 32768.0f);
            ls16 = static_cast<int16_t>(std::max(-32768L, std::min(32767L, scaled)));
        }
        if (std::isfinite(rv)) {
            long scaled = std::lround(rv * 32768.0f);
            rs16 = static_cast<int16_t>(std::max(-32768L, std::min(32767L, scaled)));
        }
        samples[i * 2] = ls16;
        samples[i * 2 + 1] = rs16;
    }
}

void PerClientAudioSession::Process(int16_t* samples, int sample_count, int channels) {
    if (!samples || sample_count <= 0 || !engines_[0]) {
        return;
    }
    if (channels != 1 && channels != 2) {
        return;
    }

    size_t remaining = static_cast<size_t>(sample_count);
    int16_t* ptr = samples;
    while (remaining > 0) {
        const size_t chunk = std::min(remaining, kMaxChunkSamples);
        if (channels == 1) {
            ProcessMonoChunk(ptr, chunk, false);
        } else {
            ProcessStereoChunk(ptr, chunk);
        }
        ptr += chunk * static_cast<size_t>(channels);
        remaining -= chunk;
    }
}

} // namespace ts3denoise
