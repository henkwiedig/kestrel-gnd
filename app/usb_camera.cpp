#include "app/usb_camera.hpp"
#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <unistd.h>
#include "base/time_util.h"
#include "hal/artosyn/ar9311_scaler.hpp"

namespace app {
namespace {
// A still screen is sent again this often: some programs take a camera that
// sends nothing for a dead one.
constexpr uint64_t kStillUs = 250000;
}  // namespace

bool UsbCamera::available() {
    return access(hal::Ar9311Ge2d::kDevice, F_OK) == 0 && !hal::Ar9311Jpeg::find_device().empty();
}

UsbCamera::UsbCamera(display::PlaneScreen& screen, int kbps, std::function<bool()> recording)
    : screen_(screen),
      recording_(std::move(recording)),
      usb_(std::make_unique<hal::Ar9311JpegEncoder>(jpeg_), dvr::UsbVideo::kSocket, kbps * 1000, 60) {}

void UsbCamera::start() {
    usb_.on_want([this](bool on) {
        { std::lock_guard<std::mutex> lk(m_); want_ = on; }
        wake_.notify_all();
    });
    thread_ = std::thread([this] { run(); });
    usb_.start();
}

void UsbCamera::stop() {
    { std::lock_guard<std::mutex> lk(m_); quit_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    usb_.stop();
}

void UsbCamera::run() {
    pthread_setname_np(pthread_self(), "usb-camera");
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(m_);
            wake_.wait(lk, [this] { return quit_ || (want_ && !failed_); });
            if (quit_) return;
        }
        hal::Ar9311Ge2d ge2d;
        screen_.watch_shown(true);
        const bool ok = watched(ge2d);
        screen_.watch_shown(false);
        usb_.detach(this);   // no buffer of ours is read after this
        jpeg_->close();
        if (!ok) {
            printf("usb video: the screen cannot be taken - no camera until a restart\n");
            failed_ = true;
        }
    }
}

// While the computer watches. False: this hardware will not do it.
bool UsbCamera::watched(hal::Ar9311Ge2d& ge2d) {
    hal::Ar9311Scaler scaler;
    int width = 0, height = 0;   // the camera's: the screen's
    uint64_t serial = 0, due = 0, sent = 0;
    uint64_t pictures = 0, compose_us = 0, longest_us = 0, scaled = 0, pixels = 0, report = get_time_us();
    int no_width = 0, no_height = 0;   // video the scaler would not take
    while (wanted()) {
        const uint64_t now = get_time_us();
        int slot = -1;
        {
            // One is coded while the next is made.
            std::lock_guard<std::mutex> lk(m_);
            for (int i = 0; i < hal::Ar9311Jpeg::kBuffers; ++i)
                if (!used_[i]) slot = i;
        }
        // A little early is on time: the screen's 60 a second do not fall on
        // the period, and a picture missed by 1 ms would be one of 16 late.
        if (slot < 0 || now + 4000 < due || !usb_.ready()) { usleep(2000); continue; }
        display::PlaneScreen::Shown s;
        if (!screen_.shown(s)) { usleep(5000); continue; }
        if (s.serial == serial && !usb_.wants_first() && now - sent < kStillUs) {
            s.hold.reset();
            usleep(2000);
            continue;
        }
        if (s.width == no_width && s.height == no_height) {
            s.hold.reset();
            usleep(20000);
            continue;
        }
        if (s.screen_width != width || s.screen_height != height) {
            usb_.detach(this);
            scaler.close();   // it holds one of the encoder's buffers
            if (!jpeg_->open(s.screen_width, s.screen_height) || !ge2d.open()) return false;
            width = s.screen_width;
            height = s.screen_height;
        }
        hal::DmaPicture video, ui;
        video.fd = s.video_fd;
        std::copy_n(s.video_offset, 3, video.offset);
        std::copy_n(s.video_stride, 3, video.stride);
        video.width = s.width;
        video.height = s.height;
        ui.width = width;
        ui.height = height;
        ui.fd = s.ui_fd;
        ui.stride[0] = s.ui_stride;
        const uint64_t started = get_time_us();
        const hal::DmaPicture out = jpeg_->input(slot);
        // Video of another size fills the screen, whatever its shape, as the
        // display shows it: scaled straight into the encoder's buffer, and
        // only the UI drawn over it there.
        const bool scale = s.width != width || s.height != height;
        if (!scale) {
            scaler.close();
        } else if (!scaler.scale(video, out)) {
            printf("usb video: no camera picture of %dx%d video on a %dx%d screen (%s)\n",
                   s.width, s.height, width, height, strerror(errno));
            no_width = s.width;
            no_height = s.height;
            s.hold.reset();
            continue;
        }
        if (!(scale ? ge2d.draw_over(ui, s.ui_used, out) : ge2d.compose(video, ui, s.ui_used, out))) {
            perror("usb video: compositor");
            return false;
        }
        const uint64_t done = get_time_us();
        s.hold.reset();
        serial = s.serial;
        sent = done;
        const uint64_t period = 1000000 / uint64_t(recording_() ? kFpsRecording : kFps);
        due = due + 2 * period < done ? now + period : due + period;
        ++pictures;
        scaled += scale;
        compose_us += done - started;
        longest_us = std::max(longest_us, done - started);
        for (const auto& r : s.ui_used) pixels += uint64_t(r.width) * uint64_t(r.height);
        { std::lock_guard<std::mutex> lk(m_); used_[slot] = true; }
        usb_.offer(this, jpeg_->buffer(slot), width, height, s.vblank_us, [this, slot] {
            std::lock_guard<std::mutex> lk(m_);
            used_[slot] = false;
        });
        if (done - report >= 5000000) {
            printf("usb video: %.1f pictures a second, compositor %.1f ms (longest %.1f), UI over %d%%, quality %d%s\n",
                   pictures * 1e6 / double(done - report), compose_us / 1e3 / double(pictures), longest_us / 1e3,
                   int(pixels * 100 / pictures / (uint64_t(width) * uint64_t(height))), jpeg_->quality(),
                   scaled ? ", scaled" : "");
            report = done;
            pictures = compose_us = longest_us = pixels = scaled = 0;
        }
    }
    return true;
}

}  // namespace app
