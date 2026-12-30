#include "hal/rockchip/mpp_jpeg.hpp"

#include <cstdio>

#include <rockchip/rk_mpi.h>

bool MppJpegEncoder::init(int width, int height, int fps, int bitrate_bps) {
    deinit();
    MppCtx  ctx = nullptr;
    MppApi* mpi = nullptr;
    if (mpp_create(&ctx, &mpi)) {
        printf("MppJpeg: mpp_create failed\n");
        return false;
    }
    if (mpp_init(ctx, MPP_CTX_ENC, MPP_VIDEO_CodingMJPEG)) {
        printf("MppJpeg: mpp_init(ENC, MJPEG) failed\n");
        mpp_destroy(ctx);
        return false;
    }
    MppEncCfg cfg = nullptr;
    if (mpp_enc_cfg_init(&cfg)) {
        printf("MppJpeg: mpp_enc_cfg_init failed\n");
        mpp_destroy(ctx);
        return false;
    }
    mpp_enc_cfg_set_s32(cfg, "prep:width",        width);
    mpp_enc_cfg_set_s32(cfg, "prep:height",       height);
    mpp_enc_cfg_set_s32(cfg, "prep:hor_stride",   width);
    mpp_enc_cfg_set_s32(cfg, "prep:ver_stride",   height);
    mpp_enc_cfg_set_s32(cfg, "prep:format",       MPP_FMT_YUV420SP);
    mpp_enc_cfg_set_s32(cfg, "prep:colorrange",   MPP_FRAME_RANGE_JPEG);
    // Variable: a plain picture is sent at the best quality and is small; only
    // a busy one is held to the bitrate, which is what USB carries.
    mpp_enc_cfg_set_s32(cfg, "rc:mode",           MPP_ENC_RC_MODE_VBR);
    mpp_enc_cfg_set_s32(cfg, "rc:bps_target",     bitrate_bps);
    mpp_enc_cfg_set_s32(cfg, "rc:bps_max",        bitrate_bps / 16 * 17);
    mpp_enc_cfg_set_s32(cfg, "rc:bps_min",        bitrate_bps / 16);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_flex",    0);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_num",     fps);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_denorm",  1);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_flex",   0);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_num",    fps);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_denorm", 1);
    mpp_enc_cfg_set_s32(cfg, "codec:type",        MPP_VIDEO_CodingMJPEG);
    mpp_enc_cfg_set_s32(cfg, "jpeg:q_factor",     80);
    mpp_enc_cfg_set_s32(cfg, "jpeg:qf_max",       92);
    mpp_enc_cfg_set_s32(cfg, "jpeg:qf_min",       30);
    const MPP_RET ret = mpi->control(ctx, MPP_ENC_SET_CFG, cfg);
    mpp_enc_cfg_deinit(cfg);
    if (ret) {
        printf("MppJpeg: MPP_ENC_SET_CFG failed (%d)\n", ret);
        mpp_destroy(ctx);
        return false;
    }
    ctx_ = ctx; mpi_ = mpi; w_ = width; h_ = height;
    printf("MppJpeg: %dx%d, up to %d kbps at %d fps\n", width, height, bitrate_bps / 1000, fps);
    return true;
}

bool MppJpegEncoder::encode(void* mpp_buffer, const std::function<void(const uint8_t*, size_t)>& sink) {
    if (!ctx_ || !mpp_buffer) return false;
    MppApi* mpi = (MppApi*)mpi_;
    MppFrame frame = nullptr;
    if (mpp_frame_init(&frame)) return false;
    mpp_frame_set_width(frame, w_);
    mpp_frame_set_height(frame, h_);
    mpp_frame_set_hor_stride(frame, w_);
    mpp_frame_set_ver_stride(frame, h_);
    mpp_frame_set_fmt(frame, MPP_FMT_YUV420SP);
    mpp_frame_set_buffer(frame, (MppBuffer)mpp_buffer);
    mpp_frame_set_eos(frame, 0);
    const MPP_RET put = mpi->encode_put_frame((MppCtx)ctx_, frame);
    mpp_frame_deinit(&frame);
    if (put) return false;
    // One packet a picture (asking for another would wait for MPP's timeout,
    // see MppH264Encoder::encode_external).
    MppPacket packet = nullptr;
    if (mpi->encode_get_packet((MppCtx)ctx_, &packet) || !packet) return false;
    const size_t len = mpp_packet_get_length(packet);
    const uint8_t* p = (const uint8_t*)mpp_packet_get_pos(packet);
    const bool ok = len && p;
    if (ok) sink(p, len);
    mpp_packet_deinit(&packet);
    return ok;
}

void MppJpegEncoder::deinit() {
    if (ctx_) mpp_destroy((MppCtx)ctx_);
    ctx_ = nullptr;
    mpi_ = nullptr;
}
