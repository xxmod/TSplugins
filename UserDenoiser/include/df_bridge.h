#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UdfHandle UdfHandle;

int udf_warmup(char* err_buf, size_t err_buf_len);

UdfHandle* udf_create(
    float atten_lim_db,
    float post_filter_beta,
    char* err_buf,
    size_t err_buf_len);

void udf_destroy(UdfHandle* handle);

size_t udf_frame_length(const UdfHandle* handle);
size_t udf_sample_rate(const UdfHandle* handle);

int udf_set_atten_lim(UdfHandle* handle, float atten_lim_db);
int udf_set_post_filter_beta(UdfHandle* handle, float beta);
int udf_reset(UdfHandle* handle);

int udf_process_frame(
    UdfHandle* handle,
    const float* input_480,
    float* output_480,
    float* out_lsnr);

#ifdef __cplusplus
}
#endif
