#include "denoiser_engine.hpp"

#include "df_bridge.h"

namespace ts3denoise {

DeepFilterNetDenoiser::DeepFilterNetDenoiser(void* raw_handle)
    : handle_(raw_handle) {
    if (handle_) {
        auto* h = static_cast<UdfHandle*>(handle_);
        frame_length_ = udf_frame_length(h);
        sample_rate_ = udf_sample_rate(h);
    }
}

DeepFilterNetDenoiser::~DeepFilterNetDenoiser() {
    if (handle_) {
        udf_destroy(static_cast<UdfHandle*>(handle_));
        handle_ = nullptr;
    }
}

size_t DeepFilterNetDenoiser::FrameLength() const {
    return frame_length_;
}

size_t DeepFilterNetDenoiser::SampleRate() const {
    return sample_rate_;
}

void DeepFilterNetDenoiser::SetAttenLimDb(float atten_lim_db) {
    if (handle_) {
        udf_set_atten_lim(static_cast<UdfHandle*>(handle_), atten_lim_db);
    }
}

void DeepFilterNetDenoiser::SetPostFilterBeta(float beta) {
    if (handle_) {
        udf_set_post_filter_beta(static_cast<UdfHandle*>(handle_), beta);
    }
}

bool DeepFilterNetDenoiser::Reset() {
    if (!handle_) {
        return false;
    }
    return udf_reset(static_cast<UdfHandle*>(handle_)) == 0;
}

bool DeepFilterNetDenoiser::ProcessFrame(const float* input, float* output, float* out_lsnr) {
    if (!handle_ || !input || !output) {
        return false;
    }
    return udf_process_frame(static_cast<UdfHandle*>(handle_), input, output, out_lsnr) == 0;
}

bool DeepFilterNetFactory::Warmup(std::string* err_msg) {
    char buf[512]{};
    const int rc = udf_warmup(buf, sizeof(buf));
    if (rc != 0 && err_msg) {
        *err_msg = buf[0] ? std::string(buf) : "udf_warmup failed";
    }
    return rc == 0;
}

std::unique_ptr<IDenoiser> DeepFilterNetFactory::Create(
    float atten_lim_db,
    float post_filter_beta,
    std::string* err_msg) {
    char buf[512]{};
    UdfHandle* h = udf_create(atten_lim_db, post_filter_beta, buf, sizeof(buf));
    if (!h) {
        if (err_msg) {
            *err_msg = buf[0] ? std::string(buf) : "udf_create failed";
        }
        return nullptr;
    }
    return std::make_unique<DeepFilterNetDenoiser>(h);
}

} // namespace ts3denoise
