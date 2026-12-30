#include "dvr/usb_video.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/shell.hpp"
#include "base/time_util.h"

namespace dvr {

namespace {
// Credits fpvos-uvc may have open at once; it uses two.
constexpr unsigned kMaxCredits = 4;
// No picture offered this long while the computer waits: asked for again (the
// screen not known yet, a recording that failed to start).
constexpr uint64_t kAskAgainUs = 3000000;
// fpvos-uvc not reading: it is dead or stuck. It reads at once otherwise.
constexpr int kSendTimeoutMs = 500;
}  // namespace

UsbVideo::UsbVideo(std::unique_ptr<hal::JpegEncoder> enc, std::string path, int bitrate_bps, int fps)
    : enc_(std::move(enc)), path_(std::move(path)), bitrate_(bitrate_bps), fps_(fps) {}

UsbVideo::~UsbVideo() { stop(); }

bool UsbVideo::start() {
    if (!enc_ || thread_.joinable()) return false;
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    if (path_.size() >= sizeof(a.sun_path)) return false;
    memcpy(a.sun_path, path_.c_str(), path_.size() + 1);
    listen_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    ::unlink(path_.c_str());   // an earlier run's
    if (listen_ < 0 || wake_ < 0 || bind(listen_, (sockaddr*)&a, sizeof a) != 0 ||
        chmod(path_.c_str(), 0600) != 0 || listen(listen_, 1) != 0) {
        printf("usb video: %s: %s\n", path_.c_str(), strerror(errno));
        if (listen_ >= 0) close(listen_);
        if (wake_ >= 0) close(wake_);
        listen_ = wake_ = -1;
        return false;
    }
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void UsbVideo::stop() {
    if (!thread_.joinable()) return;
    { std::lock_guard<std::mutex> lk(m_); quit_ = true; }
    wake();
    thread_.join();
    close(listen_);
    close(wake_);
    listen_ = wake_ = -1;
    ::unlink(path_.c_str());
}

void UsbVideo::wake() {
    const uint64_t one = 1;
    if (write(wake_, &one, sizeof one) < 0) { /* full: it is awake */ }
}

bool UsbVideo::ready(bool one_at_most) const {
    std::lock_guard<std::mutex> lk(m_);
    if (one_at_most && (next_.buffer || encoding_)) return false;
    return client_ >= 0 && credits_ > 0 && !failed_;
}

bool UsbVideo::wants_first() const {
    std::lock_guard<std::mutex> lk(m_);
    return first_ && client_ >= 0 && credits_ > 0 && !failed_;
}

bool UsbVideo::failed() const {
    std::lock_guard<std::mutex> lk(m_);
    return failed_;
}

void UsbVideo::offer(const void* owner, void* buffer, int w, int h, uint64_t shown_us,
                     std::function<void()> release) {
    {
        std::lock_guard<std::mutex> lk(m_);
        last_offer_us_ = get_time_us();
        if (client_ < 0 || !credits_ || failed_ || !buffer) {
            if (release) release();
        } else {
            if (next_.release) next_.release();   // the picture before, not begun: this one is newer
            next_ = {owner, buffer, w, h, shown_us, std::move(release)};
            first_ = false;
        }
    }
    wake();
}

void UsbVideo::detach(const void* owner) {
    std::unique_lock<std::mutex> lk(m_);
    if (next_.buffer && next_.owner == owner) {
        if (next_.release) next_.release();
        next_ = {};
    }
    idle_.wait(lk, [&] { return encoding_ != owner; });
}

void UsbVideo::drop_client() {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (client_ < 0) return;
        close(client_);
        client_ = -1;
        credits_ = 0;
        first_ = false;
        if (next_.release) next_.release();
        next_ = {};
    }
    printf("usb video: the computer closed the camera\n");
    if (on_want_) on_want_(false);
}

// The encoder, and the picture out. The buffer is let go before the sending.
void UsbVideo::send_shot(const Shot& s) {
    bool ok = true;
    if (s.w != enc_w_ || s.h != enc_h_) {
        ok = enc_->init(s.w, s.h, fps_, bitrate_);
        enc_w_ = ok ? s.w : 0;
        enc_h_ = ok ? s.h : 0;
    }
    const bool usable = ok;
    Header hd = {kMagic, 0, s.shown_us};
    out_.clear();
    if (ok)
        ok = enc_->encode(s.buffer, [&](const uint8_t* p, size_t n) {
            // One copy out of the encoder's (uncached) memory.
            hd.len = (uint32_t)n;
            out_.resize(sizeof hd + n);
            memcpy(out_.data(), &hd, sizeof hd);
            memcpy(out_.data() + sizeof hd, p, n);
        }) && hd.len;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (s.release) s.release();   // before detach() can return: its owner may go then
        encoding_ = nullptr;
        if (!usable) failed_ = true;
        if (!ok) credits_++;   // nothing went out for it
    }
    idle_.notify_all();
    if (!usable) {
        printf("usb video: no JPEG encoder here - the camera has no picture\n");
        drop_client();
        return;
    }
    if (!ok) return;
    for (size_t at = 0; at < out_.size();) {
        const ssize_t n = send(client_, out_.data() + at, out_.size() - at, MSG_NOSIGNAL);
        if (n > 0) { at += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        drop_client();     // half a picture: only a new connection is in step again
        return;
    }
}

void UsbVideo::run() {
    pthread_setname_np(pthread_self(), "usb-video");
    for (;;) {
        Shot s;
        bool ask = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (quit_) break;
            if (next_.buffer && credits_ && client_ >= 0) {
                s = std::move(next_);
                next_ = {};
                credits_--;
                encoding_ = s.owner;
            } else if (client_ >= 0 && !failed_ && get_time_us() - last_offer_us_ > kAskAgainUs) {
                last_offer_us_ = get_time_us();
                ask = true;
            }
        }
        if (s.buffer) send_shot(s);
        else if (ask && on_want_) on_want_(true);

        pollfd p[3] = {{wake_, POLLIN, 0}, {listen_, POLLIN, 0}, {client_, POLLIN, 0}};
        // Straight on with a picture that came during the last one.
        bool more;
        { std::lock_guard<std::mutex> lk(m_); more = next_.buffer && credits_; }
        if (poll(p, 3, more ? 0 : 1000) < 0 && errno != EINTR) break;
        if (p[0].revents) {
            uint64_t n;
            if (read(wake_, &n, sizeof n) < 0) { /* nothing in it */ }
        }
        if (client_ >= 0 && p[2].revents) {
            uint8_t b[16];
            const ssize_t n = recv(client_, b, sizeof b, MSG_DONTWAIT);
            if (n > 0) {
                std::lock_guard<std::mutex> lk(m_);
                credits_ = std::min(credits_ + (unsigned)n, kMaxCredits);
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                drop_client();
            }
        }
        if (p[1].revents) {
            const int fd = accept4(listen_, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) continue;
            drop_client();         // one camera: the newer connection has it
            const timeval tv = {kSendTimeoutMs / 1000, (kSendTimeoutMs % 1000) * 1000};
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            {
                std::lock_guard<std::mutex> lk(m_);
                client_ = fd;
                credits_ = 0;
                first_ = true;
                last_offer_us_ = get_time_us();
            }
            printf("usb video: the computer opened the camera\n");
            if (on_want_) on_want_(true);
        }
    }
    drop_client();
    enc_->deinit();
    enc_w_ = enc_h_ = 0;
}

namespace usb_video {

static constexpr const char* kHelper = "/usr/sbin/fpvos-usb-video";
static constexpr const char* kStatus = "/run/fpvos-usb-video.status";

bool available() { return access(kHelper, X_OK) == 0; }

void apply(bool on, int w, int h) {
    if (!available()) return;
    std::string cmd = std::string(kHelper) + (on ? " on " + std::to_string(w) + " " + std::to_string(h) : " off");
    // One at a time and in the order asked: OFF pressed after ON ends OFF.
    static std::mutex order;
    static uint64_t asked = 0;
    uint64_t mine;
    { std::lock_guard<std::mutex> lk(order); mine = ++asked; }
    std::thread([cmd, mine] {
        pthread_setname_np(pthread_self(), "usb-video-set");
        static std::mutex one;
        std::lock_guard<std::mutex> lk(one);
        { std::lock_guard<std::mutex> l(order); if (mine != asked) return; }
        const int rc = run_shell((cmd + " >/dev/null 2>&1").c_str());
        printf("usb video: %s: %s\n", cmd.c_str(), rc == 0 ? "ok" : "failed");
    }).detach();
}

std::string status() {
    FILE* f = fopen(kStatus, "re");
    if (!f) return {};
    char line[160] = {};
    if (!fgets(line, sizeof line, f)) line[0] = '\0';
    fclose(f);
    line[strcspn(line, "\r\n")] = '\0';
    return line;
}

}  // namespace usb_video
}  // namespace dvr
