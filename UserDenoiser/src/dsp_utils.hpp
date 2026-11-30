#pragma once

#include <cstddef>
#include <cstdint>

namespace ts3denoise {

class BiquadHighPass {
public:
    BiquadHighPass(double sample_rate = 48000.0, double cutoff_hz = 80.0);

    void Configure(double sample_rate, double cutoff_hz);
    void Reset();
    void ProcessInPlace(float* samples, size_t count);

private:
    float b0_ = 1.0f;
    float b1_ = 0.0f;
    float b2_ = 0.0f;
    float a1_ = 0.0f;
    float a2_ = 0.0f;
    float z1_ = 0.0f;
    float z2_ = 0.0f;
};

void ApplyGainAndSoftLimiter(float* samples, size_t count, float gain_db);
void Int16ToFloat(const int16_t* src, float* dst, size_t count);
void FloatToInt16(const float* src, int16_t* dst, size_t count);

} // namespace ts3denoise
