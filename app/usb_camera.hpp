#pragma once
// DVR > USB Video on the AR9311 receivers: what the screen shows, blended
// again into a buffer of its own by the compositor and sent as JPEGs while the
// computer has the camera open (dvr/usb_video.hpp). Nothing runs and nothing
// is allocated otherwise.
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include "display/plane_screen.hpp"
#include "dvr/usb_video.hpp"
#include "hal/artosyn/ar9311_jpeg.hpp"

namespace app {

class UsbCamera {
public:
    static constexpr int kFps = 30;
    // While a recording runs: its encoder shares the memory, and at 30 a
    // second pictures were missing from the recording.
    static constexpr int kFpsRecording = 15;
    // This firmware has the two drivers.
    static bool available();
    // recording: asked for each picture, from the camera's thread.
    UsbCamera(display::PlaneScreen& screen, int kbps, std::function<bool()> recording);
    ~UsbCamera() { stop(); }
    void start();
    void stop();   // before the screen stops
    bool failed() const { return failed_ || usb_.failed(); }
private:
    void run();
    bool watched(hal::Ar9311Ge2d& ge2d);
    bool wanted() { std::lock_guard<std::mutex> lk(m_); return want_ && !quit_; }

    display::PlaneScreen& screen_;
    const std::function<bool()> recording_;
    std::shared_ptr<hal::Ar9311Jpeg> jpeg_ = std::make_shared<hal::Ar9311Jpeg>();
    dvr::UsbVideo usb_;
    std::mutex m_;
    std::condition_variable wake_;
    bool want_ = false, quit_ = false;
    bool used_[hal::Ar9311Jpeg::kBuffers] = {};
    std::atomic<bool> failed_{false};
    std::thread thread_;
};

}  // namespace app
