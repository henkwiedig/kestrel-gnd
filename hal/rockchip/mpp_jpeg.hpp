#ifndef MPP_JPEG_HPP
#define MPP_JPEG_HPP

#include "hal/jpeg_encoder.hpp"

// JPEGs from the RK3568's JPEG encoder (the VEPU2) through Rockchip MPP. A
// block of its own beside the H.264/H.265 one (the RKVENC, mpp_encoder.hpp),
// so a JPEG takes no time from a recording's encoder.
class MppJpegEncoder : public hal::JpegEncoder {
    public:
        ~MppJpegEncoder() override { deinit(); }
        bool init(int width, int height, int fps, int bitrate_bps) override;
        bool encode(void* mpp_buffer, const std::function<void(const uint8_t*, size_t)>& sink) override;
        void deinit() override;

    private:
        void* ctx_ = nullptr;   // MppCtx
        void* mpi_ = nullptr;   // MppApi*
        int   w_ = 0, h_ = 0;
};

#endif
