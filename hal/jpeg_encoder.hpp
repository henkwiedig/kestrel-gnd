#pragma once
// HAL: the screen's composites (hal/screen_out.hpp) as JPEGs, each one on its
// own: what a USB camera sends (dvr/usb_video.hpp).
#include <cstddef>
#include <cstdint>
#include <functional>

namespace hal {

// The memory such a composite has to have. The RK3568's JPEG encoder reads whole
// 16-line blocks and leaves out of the JPEG what is past the picture: of a
// 1080-line one it reads 1088. Memory that ends with the picture is a page
// fault on every encode, and the reset after a fault cuts the RGA's bus too
// (one power domain): an RGA interrupt just then stopped the kernel.
constexpr size_t jpeg_input_size(int width, int height) {
    return (size_t)width * (((size_t)height + 15) & ~(size_t)15) * 3 / 2;
}

class JpegEncoder {
public:
    virtual ~JpegEncoder() = default;
    // NV12 in, BT.601 full range (what JPEG means by YCbCr). The quality is
    // steered to bitrate_bps at fps pictures a second.
    virtual bool init(int width, int height, int fps, int bitrate_bps) = 0;
    // One of a ScreenEncoder's input buffers (input_buffer()) of that size,
    // read where it is. sink gets the whole JPEG, once, before this returns.
    virtual bool encode(void *buffer, const std::function<void(const uint8_t *, size_t)> &sink) = 0;
    virtual void deinit() = 0;
};

}  // namespace hal
