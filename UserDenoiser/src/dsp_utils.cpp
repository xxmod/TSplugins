#include "dsp_utils.hpp"

#include <algorithm>
#include <cmath>

namespace ts3denoise {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kButterworthQ = 0.70710678118654752440;

} // namespace

BiquadHighPass::BiquadHighPass(double sample_rate, double cutoff_hz) {
    Configure(sample_rate, cutoff_hz);
}

void BiquadHighPass::Configure(double sample_rate, double cutoff_hz) {
    if (sample_rate <= 0.0 || cutoff_hz <= 0.0 || cutoff_hz >= sample_rate * 0.49) {
        b0_ = 1.0f;
        b1_ = 0.0f;
        b2_ = 0.0f;
        a1_ = 0.0f;
        a2_ = 0.0f;
        Reset();
        return;
    }

    const double w0 = 2.0 * kPi * cutoff_hz / sample_rate;
    const double cos_w0 = std::cos(w0);
    const double sin_w0 = std::sin(w0);
    const double alpha = sin_w0 / (2.0 * kButterworthQ);

    const double a0 = 1.0 + alpha;
    const double inv_a0 = 1.0 / a0;

    b0_ = static_cast<float>(((1.0 + cos_w0) * 0.5) * inv_a0);
    b1_ = static_cast<float>((-(1.0 + cos_w0)) * inv_a0);
    b2_ = static_cast<float>(((1.0 + cos_w0) * 0.5) * inv_a0);
    a1_ = static_cast<float>((-2.0 * cos_w0) * inv_a0);
    a2_ = static_cast<float>((1.0 - alpha) * inv_a0);
    Reset();
}

void BiquadHighPass::Reset() {
    z1_ = 0.0f;
    z2_ = 0.0f;
}

void BiquadHighPass::ProcessInPlace(float* samples, size_t count) {
    if (!samples || count == 0) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const float x = std::isfinite(samples[i]) ? samples[i] : 0.0f;
        const float y = b0_ * x + z1_;
        z1_ = b1_ * x - a1_ * y + z2_;
        z2_ = b2_ * x - a2_ * y;
        samples[i] = y;
    }
}

void ApplyGainAndSoftLimiter(float* samples, size_t count, float gain_db) {
    if (!samples || count == 0) {
        return;
    }
    const float gain = (std::fabs(gain_db) > 0.01f && std::isfinite(gain_db))
                           ? std::pow(10.0f, gain_db / 20.0f)
                           : 1.0f;
    constexpr float kKnee = 0.92f;
    constexpr float kHeadroom = 0.075f; // max asymptotic output = 0.995f

    for (size_t i = 0; i < count; ++i) {
        float x = samples[i];
        if (!std::isfinite(x)) {
            samples[i] = 0.0f;
            continue;
        }
        x *= gain;
        const float abs_x = std::fabs(x);
        if (abs_x > kKnee) {
            const float sign = (x >= 0.0f) ? 1.0f : -1.0f;
            const float excess = abs_x - kKnee;
            x = sign * (kKnee + kHeadroom * std::tanh(excess / kHeadroom));
        }
        samples[i] = x;
    }
}

void Int16ToFloat(const int16_t* src, float* dst, size_t count) {
    if (!src || !dst || count == 0) {
        return;
    }
    constexpr float kScale = 1.0f / 32768.0f;
    for (size_t i = 0; i < count; ++i) {
        dst[i] = static_cast<float>(src[i]) * kScale;
    }
}

void FloatToInt16(const float* src, int16_t* dst, size_t count) {
    if (!src || !dst || count == 0) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        float v = src[i];
        if (!std::isfinite(v)) {
            dst[i] = 0;
            continue;
        }
        long scaled = std::lround(v * 32768.0f);
        scaled = std::max(-32768L, std::min(32767L, scaled));
        dst[i] = static_cast<int16_t>(scaled);
    }
}

} // namespace ts3denoise
