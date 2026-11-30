use std::ffi::c_char;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::slice;
use std::sync::OnceLock;

use df::tract::{DfParams, DfTract, ReduceMask, RuntimeParams};
use ndarray::{ArrayView2, ArrayViewMut2};

pub struct UdfHandle {
    active: DfTract,
    clean_template: DfTract,
    atten_lim_db: f32,
    post_filter_beta: f32,
}

static MODEL_PARAMS: OnceLock<Result<DfParams, String>> = OnceLock::new();

fn load_model_params() -> Result<DfParams, String> {
    catch_unwind(AssertUnwindSafe(DfParams::default))
        .map_err(|_| "Failed to unpack embedded DeepFilterNet3 model".to_string())
}

fn get_model_params() -> Result<&'static DfParams, &'static str> {
    let res = MODEL_PARAMS.get_or_init(load_model_params);
    match res {
        Ok(p) => Ok(p),
        Err(e) => Err(e.as_str()),
    }
}

unsafe fn write_err(err_buf: *mut c_char, err_buf_len: usize, msg: &str) {
    if err_buf.is_null() || err_buf_len == 0 {
        return;
    }
    let bytes = msg.as_bytes();
    let copy_len = bytes.len().min(err_buf_len.saturating_sub(1));
    if copy_len > 0 {
        ptr::copy_nonoverlapping(bytes.as_ptr(), err_buf.cast::<u8>(), copy_len);
    }
    *err_buf.add(copy_len) = 0;
}

fn sanitize_atten_lim(db: f32) -> f32 {
    if !db.is_finite() {
        25.0
    } else {
        db.clamp(0.0, 100.0)
    }
}

fn sanitize_post_filter_beta(beta: f32) -> f32 {
    if !beta.is_finite() {
        0.0
    } else {
        beta.clamp(0.0, 0.05)
    }
}

fn build_clean_tract(params: &DfParams) -> Result<DfTract, String> {
    let rp = RuntimeParams::default_with_ch(1)
        .with_atten_lim(100.0)
        .with_thresholds(-15.0, 35.0, 35.0)
        .with_post_filter(0.0)
        .with_mask_reduce(ReduceMask::MAX);
    DfTract::new(params.clone(), &rp)
        .map_err(|e| format!("Failed to initialize DeepFilterNet3 runtime: {e:?}"))
}

#[no_mangle]
pub unsafe extern "C" fn udf_warmup(err_buf: *mut c_char, err_buf_len: usize) -> i32 {
    let res = catch_unwind(AssertUnwindSafe(|| -> Result<(), String> {
        let params = get_model_params().map_err(|s| s.to_string())?;
        let _ = build_clean_tract(params)?;
        Ok(())
    }));
    match res {
        Ok(Ok(())) => 0,
        Ok(Err(msg)) => {
            write_err(err_buf, err_buf_len, &msg);
            -1
        }
        Err(_) => {
            write_err(err_buf, err_buf_len, "Rust panic inside udf_warmup");
            -2
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn udf_create(
    atten_lim_db: f32,
    post_filter_beta: f32,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> *mut UdfHandle {
    let res = catch_unwind(AssertUnwindSafe(|| -> Result<UdfHandle, String> {
        let params = get_model_params().map_err(|s| s.to_string())?;
        let clean_template = build_clean_tract(params)?;
        let mut active = clean_template.clone();
        let lim = sanitize_atten_lim(atten_lim_db);
        let beta = sanitize_post_filter_beta(post_filter_beta);
        active.set_atten_lim(lim);
        active.set_pf_beta(beta);
        Ok(UdfHandle {
            active,
            clean_template,
            atten_lim_db: lim,
            post_filter_beta: beta,
        })
    }));

    match res {
        Ok(Ok(handle)) => Box::into_raw(Box::new(handle)),
        Ok(Err(msg)) => {
            write_err(err_buf, err_buf_len, &msg);
            ptr::null_mut()
        }
        Err(_) => {
            write_err(err_buf, err_buf_len, "Rust panic inside udf_create");
            ptr::null_mut()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn udf_destroy(handle: *mut UdfHandle) {
    if handle.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        drop(Box::from_raw(handle));
    }));
}

#[no_mangle]
pub unsafe extern "C" fn udf_frame_length(handle: *const UdfHandle) -> usize {
    if handle.is_null() {
        return 480;
    }
    catch_unwind(AssertUnwindSafe(|| (*handle).active.hop_size)).unwrap_or(480)
}

#[no_mangle]
pub unsafe extern "C" fn udf_sample_rate(handle: *const UdfHandle) -> usize {
    if handle.is_null() {
        return 48000;
    }
    catch_unwind(AssertUnwindSafe(|| (*handle).active.sr)).unwrap_or(48000)
}

#[no_mangle]
pub unsafe extern "C" fn udf_set_atten_lim(handle: *mut UdfHandle, atten_lim_db: f32) -> i32 {
    if handle.is_null() {
        return -1;
    }
    let res = catch_unwind(AssertUnwindSafe(|| {
        let h = &mut *handle;
        let lim = sanitize_atten_lim(atten_lim_db);
        h.atten_lim_db = lim;
        h.active.set_atten_lim(lim);
    }));
    if res.is_ok() { 0 } else { -2 }
}

#[no_mangle]
pub unsafe extern "C" fn udf_set_post_filter_beta(handle: *mut UdfHandle, beta: f32) -> i32 {
    if handle.is_null() {
        return -1;
    }
    let res = catch_unwind(AssertUnwindSafe(|| {
        let h = &mut *handle;
        let b = sanitize_post_filter_beta(beta);
        h.post_filter_beta = b;
        h.active.set_pf_beta(b);
    }));
    if res.is_ok() { 0 } else { -2 }
}

#[no_mangle]
pub unsafe extern "C" fn udf_reset(handle: *mut UdfHandle) -> i32 {
    if handle.is_null() {
        return -1;
    }
    let res = catch_unwind(AssertUnwindSafe(|| {
        let h = &mut *handle;
        let mut fresh = h.clean_template.clone();
        fresh.set_atten_lim(h.atten_lim_db);
        fresh.set_pf_beta(h.post_filter_beta);
        h.active = fresh;
    }));
    if res.is_ok() { 0 } else { -2 }
}

#[no_mangle]
pub unsafe extern "C" fn udf_process_frame(
    handle: *mut UdfHandle,
    input_480: *const f32,
    output_480: *mut f32,
    out_lsnr: *mut f32,
) -> i32 {
    if handle.is_null() || input_480.is_null() || output_480.is_null() {
        return -1;
    }
    let res = catch_unwind(AssertUnwindSafe(|| -> i32 {
        let h = &mut *handle;
        let hop = h.active.hop_size;
        let in_slice = slice::from_raw_parts(input_480, hop);
        let out_slice = slice::from_raw_parts_mut(output_480, hop);

        let Ok(in_view) = ArrayView2::from_shape((1, hop), in_slice) else {
            return -3;
        };
        let Ok(out_view) = ArrayViewMut2::from_shape((1, hop), out_slice) else {
            return -3;
        };

        match h.active.process(in_view, out_view) {
            Ok(lsnr) => {
                for sample in out_slice.iter_mut() {
                    if !sample.is_finite() {
                        *sample = 0.0;
                    } else {
                        *sample = sample.clamp(-1.0, 1.0);
                    }
                }
                if !out_lsnr.is_null() {
                    *out_lsnr = if lsnr.is_finite() { lsnr } else { 0.0 };
                }
                0
            }
            Err(_) => {
                for (dst, &src) in out_slice.iter_mut().zip(in_slice.iter()) {
                    *dst = if src.is_finite() { src.clamp(-1.0, 1.0) } else { 0.0 };
                }
                -4
            }
        }
    }));

    res.unwrap_or(-2)
}
