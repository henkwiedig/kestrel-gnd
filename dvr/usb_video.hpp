#pragma once
// DVR > USB Video: the screen, video and HUD, as a USB camera (UVC) on the
// computer, beside the receiver's own picture.
//
// fpvOS has the USB side: fpvos-usb-video adds the camera to the USB gadget and
// runs fpvos-uvc, which answers the computer and connects here, to kSocket,
// while an application there has the camera open. Connected is what "wanted"
// means: until then nothing is composited, encoded or sent.
//
// Made for low delay, end to end:
// - the picture is a composite the screen recorder's sampler makes after the
//   display has shown it (DVR::run_screen_rga). The display never waits here;
// - each picture is a JPEG of its own, encoded beside a recording's encoder;
// - fpvos-uvc asks for each picture (a byte, a credit) when USB has room for
//   it. Without a credit pictures are let go, not queued, and of two that come
//   while one is encoded only the newer is kept: what is sent is always the
//   latest picture, however slow USB or the computer is.
//
// On the socket, to fpvos-uvc: a Header, then len bytes of JPEG, per credit.
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "hal/jpeg_encoder.hpp"

namespace dvr {

class UsbVideo {
public:
    static constexpr const char* kSocket = "/run/kestrel-usb-video.sock";
    static constexpr uint32_t kMagic = 0x4a56554bu;   // "KUVJ"
    struct Header {
        uint32_t magic;
        uint32_t len;
        uint64_t shown_us;   // when the screen showed it, CLOCK_MONOTONIC: fpvos-uvc logs the delay
    };

    UsbVideo(std::unique_ptr<hal::JpegEncoder> enc, std::string path, int bitrate_bps, int fps = 60);
    ~UsbVideo();
    UsbVideo(const UsbVideo&) = delete;
    UsbVideo& operator=(const UsbVideo&) = delete;

    // Told true when the computer opens the camera (and again every few
    // seconds while no picture comes), false when it closes it. Must not wait.
    // Before start().
    void on_want(std::function<void(bool)> f) { on_want_ = std::move(f); }
    bool start();
    void stop();

    // ---- the sampler's ----
    // A picture would be taken now. one_at_most: and none is held yet - a
    // recording's sampler needs its other buffers for the recording.
    bool ready(bool one_at_most = false) const;
    // The computer has had no picture yet: one is due even of a still screen.
    bool wants_first() const;
    // A composite, w x h; release() is called once it is read or let go, on
    // any thread and under this one's lock: it must not call back here.
    void offer(const void* owner, void* buffer, int w, int h, uint64_t shown_us, std::function<void()> release);
    // The owner's buffers are going: back from here, none is held.
    void detach(const void* owner);

    // The JPEG encoder could not be used, for the menu to say.
    bool failed() const;

private:
    struct Shot {
        const void* owner = nullptr;
        void* buffer = nullptr;
        int w = 0, h = 0;
        uint64_t shown_us = 0;
        std::function<void()> release;
    };
    void run();
    void wake();
    void drop_client();
    void send_shot(const Shot& s);

    std::unique_ptr<hal::JpegEncoder> enc_;
    const std::string path_;
    const int bitrate_, fps_;
    std::function<void(bool)> on_want_;
    std::thread thread_;
    int listen_ = -1, wake_ = -1;

    mutable std::mutex m_;
    std::condition_variable idle_;
    bool quit_ = false, failed_ = false, first_ = false;
    int client_ = -1;              // written by the thread alone
    unsigned credits_ = 0;
    Shot next_;                    // buffer null: none
    const void* encoding_ = nullptr;   // whose buffer is being read
    uint64_t last_offer_us_ = 0;

    int enc_w_ = 0, enc_h_ = 0;    // the thread's
    std::vector<uint8_t> out_;
};

// fpvos-usb-video, which adds the camera to the USB gadget and takes it away.
namespace usb_video {
bool available();                       // this firmware has it
// Asks it (on a thread: the gadget is bound again, about a second).
void apply(bool on, int w, int h);
// Its status line: starting | waiting <why> | on <w>x<h> | off | failed <why>;
// "" when it has not run.
std::string status();
}  // namespace usb_video

}  // namespace dvr
