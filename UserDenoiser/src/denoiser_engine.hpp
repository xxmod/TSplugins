#pragma once

#include <cstddef>
#include <memory>
#include <string>

namespace ts3denoise {

class IDenoiser {
public:
    virtual ~IDenoiser() = default;

    virtual size_t FrameLength() const = 0;
    virtual size_t SampleRate() const = 0;
    virtual void SetAttenLimDb(float atten_lim_db) = 0;
    virtual void SetPostFilterBeta(float beta) = 0;
    virtual bool Reset() = 0;
    virtual bool ProcessFrame(const float* input, float* output, float* out_lsnr = nullptr) = 0;
};

class IDenoiserFactory {
public:
    virtual ~IDenoiserFactory() = default;

    virtual bool Warmup(std::string* err_msg = nullptr) = 0;
    virtual std::unique_ptr<IDenoiser> Create(
        float atten_lim_db,
        float post_filter_beta,
        std::string* err_msg = nullptr) = 0;
};

class DeepFilterNetDenoiser final : public IDenoiser {
public:
    explicit DeepFilterNetDenoiser(void* raw_handle);
    ~DeepFilterNetDenoiser() override;

    DeepFilterNetDenoiser(const DeepFilterNetDenoiser&) = delete;
    DeepFilterNetDenoiser& operator=(const DeepFilterNetDenoiser&) = delete;

    size_t FrameLength() const override;
    size_t SampleRate() const override;
    void SetAttenLimDb(float atten_lim_db) override;
    void SetPostFilterBeta(float beta) override;
    bool Reset() override;
    bool ProcessFrame(const float* input, float* output, float* out_lsnr = nullptr) override;

private:
    void* handle_ = nullptr;
    size_t frame_length_ = 480;
    size_t sample_rate_ = 48000;
};

class DeepFilterNetFactory final : public IDenoiserFactory {
public:
    bool Warmup(std::string* err_msg = nullptr) override;
    std::unique_ptr<IDenoiser> Create(
        float atten_lim_db,
        float post_filter_beta,
        std::string* err_msg = nullptr) override;
};

} // namespace ts3denoise
