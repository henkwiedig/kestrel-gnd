#pragma once
// The AR9311's scaler (fpvOS: the ar9311-scaler V4L2 driver): a decoded
// picture brought to another size, straight into a buffer of someone else's.
// For the USB camera (app/usb_camera.hpp), when the video is not the screen's
// size.
#include <cstdint>
#include "hal/artosyn/ar9311_jpeg.hpp"

namespace hal {

class Ar9311Scaler {
public:
    ~Ar9311Scaler() { close(); }
    // in, all of it, as out (both I420; ~9 ms to 1080p, ~6 ms from it). Waits
    // for it. Holds on to the last buffers of both until close().
    bool scale(const DmaPicture& in, const DmaPicture& out);
    void close();
    // A picture's buffer as V4L2 lays I420 out: the planes one after the
    // other, the chroma at half the luma's stride, and the picture from
    // column x, row y of it (a 4:3 one's first rows are not shown).
    struct Place {
        uint32_t rows = 0, x = 0, y = 0;   // rows of luma, shown or not; 0: not laid out so
        bool operator==(const Place& o) const { return rows == o.rows && x == o.x && y == o.y; }
    };
    static Place place(const DmaPicture& p) {
        const uint32_t s = p.stride[0];
        if (!s || s % 32 || p.stride[1] != s / 2 || p.stride[2] != s / 2 || p.offset[2] <= p.offset[1]) return {};
        // The two chroma planes lie a quarter of the luma plane apart.
        const uint64_t luma = uint64_t(p.offset[2] - p.offset[1]) * 4;
        const Place at{uint32_t(luma / s), p.offset[0] % s, p.offset[0] / s};
        if (luma % s || at.rows % 2 || at.x % 2 || at.y % 2) return {};
        if (p.offset[1] != luma + at.y / 2 * (s / 2) + at.x / 2) return {};
        if (at.x + uint32_t(p.width) > s || at.y + uint32_t(p.height) > at.rows) return {};
        return at;
    }
private:
    struct Side {
        int width = 0, height = 0;
        uint32_t stride = 0, size = 0;
        Place at;
        bool operator==(const Side& o) const {
            return width == o.width && height == o.height && stride == o.stride && at == o.at;
        }
    };
    bool open(const Side& in, const Side& out);
    bool set_side(uint32_t type, Side& s);
    int fd_ = -1;
    Side in_, out_;
};

}  // namespace hal
