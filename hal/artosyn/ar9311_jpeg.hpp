#pragma once
// The AR9311's JPEG encoder (fpvOS: the ar9311-jpeg V4L2 driver) behind
// hal::JpegEncoder, and its compositor (ar9311-ge2d): a picture and the UI over
// it written straight into the encoder's buffers. For the USB camera
// (app/usb_camera.hpp).
#include <atomic>
#include <string>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
#include "base/damage.hpp"
#include "hal/jpeg_encoder.hpp"

namespace hal {

// A picture in a DMA-BUF: I420's three planes, or ARGB's one.
struct DmaPicture {
    int fd = -1;
    uint32_t offset[3] = {}, stride[3] = {};
    int width = 0, height = 0;
};

// "" when no V4L2 device's name has this in it.
std::string find_video_device(const char* name);

// Its input buffers, owned here: open() while the camera is watched, close()
// after - 7 MB of the codec's memory. encode() takes buffer(i).
class Ar9311Jpeg {
public:
    static constexpr int kBuffers = 2;
    static std::string find_device();   // "" without the driver
    ~Ar9311Jpeg() { close(); }
    bool open(int width, int height);
    void close();
    void* buffer(int i) { return &in_[i]; }
    DmaPicture input(int i) const;
    // target: bytes a picture; the quality follows it.
    bool encode(void* buffer, size_t target, const std::function<void(const uint8_t*, size_t)>& sink);
    int quality() const { return quality_; }
private:
    struct Input { int fd = -1; };
    struct Output { void* map = nullptr; size_t size = 0; };
    bool set_quality(int q);
    std::mutex m_;
    int fd_ = -1, width_ = 0, height_ = 0, coded_ = 0, stride_ = 0;
    size_t input_size_ = 0;
    Input in_[kBuffers];
    Output out_;
    uint32_t out_index_ = 0;
    std::atomic<int> quality_{80};
};

// What dvr::UsbVideo drives.
class Ar9311JpegEncoder final : public JpegEncoder {
public:
    explicit Ar9311JpegEncoder(std::shared_ptr<Ar9311Jpeg> jpeg) : jpeg_(std::move(jpeg)) {}
    bool init(int, int, int fps, int bitrate_bps) override { target_ = size_t(bitrate_bps) / 8 / size_t(fps); return true; }
    bool encode(void* buffer, const std::function<void(const uint8_t*, size_t)>& sink) override {
        return jpeg_->encode(buffer, target_, sink);
    }
    void deinit() override {}
private:
    std::shared_ptr<Ar9311Jpeg> jpeg_;
    size_t target_ = 0;
};

class Ar9311Ge2d {
public:
    static constexpr size_t kMaxRects = 8;
    static constexpr const char* kDevice = "/dev/ar9311-ge2d";
    ~Ar9311Ge2d() { close(); }
    bool open();
    void close();
    // video, and ui's pixels in rects over it, into out (video's size). Waits
    // for it: ~16 ms at 1080p, and ~11 ns each pixel of the UI.
    bool compose(const DmaPicture& video, const DmaPicture& ui, const std::vector<base::Damage>& rects, const DmaPicture& out) {
        return draw(&video, ui, rects, out);
    }
    // The same where out holds the picture already (Ar9311Scaler): the UI's
    // pixels only.
    bool draw_over(const DmaPicture& ui, const std::vector<base::Damage>& rects, const DmaPicture& out) {
        return draw(nullptr, ui, rects, out);
    }
private:
    bool draw(const DmaPicture* video, const DmaPicture& ui, const std::vector<base::Damage>& rects, const DmaPicture& out);
    int fd_ = -1;
};

}  // namespace hal
