// DVR > USB Video's hand-over to fpvos-uvc (dvr/usb_video.hpp), with a stand-in
// JPEG encoder and this test as fpvos-uvc: nothing without a credit, the newest
// picture of those that came meanwhile, and every buffer let go exactly once -
// before detach() returns, whatever the computer does.
#include "dvr/usb_video.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace std::chrono_literals;

static void check(bool ok, const char* what) {
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); exit(1); }
}
template <class F> static bool soon(F f) {
    for (int i = 0; i < 400; i++) { if (f()) return true; std::this_thread::sleep_for(5ms); }
    return false;
}

static std::atomic<int> g_encode_ms{0};
static std::atomic<bool> g_no_encoder{false};
struct FakeJpeg : hal::JpegEncoder {
    int w = 0;
    bool init(int width, int, int, int) override { w = width; return !g_no_encoder; }
    bool encode(void* b, const std::function<void(const uint8_t*, size_t)>& sink) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(g_encode_ms));
        std::vector<uint8_t> j(300000, *static_cast<uint8_t*>(b));   // more than a socket holds
        sink(j.data(), j.size());
        return true;
    }
    void deinit() override {}
};

static int dial(const std::string& path) {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path.c_str());
    const timeval tv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    check(connect(fd, (sockaddr*)&a, sizeof a) == 0, "connect");
    return fd;
}
static void credit(int fd, int n = 1) { check(write(fd, "cccc", (size_t)n) == n, "credit"); }
// The picture's first byte: which one it is. -1: the connection ended.
static int picture(int fd) {
    dvr::UsbVideo::Header h;
    if (recv(fd, &h, sizeof h, MSG_WAITALL) != (ssize_t)sizeof h) return -1;
    check(h.magic == dvr::UsbVideo::kMagic && h.len == 300000 && h.shown_us == 77, "header");
    std::vector<uint8_t> j(h.len);
    check(recv(fd, j.data(), h.len, MSG_WAITALL) == (ssize_t)h.len, "body");
    check(j.front() == j.back(), "one picture's bytes");
    return j[0];
}
static bool quiet(int fd) {
    uint8_t b;
    std::this_thread::sleep_for(60ms);
    return recv(fd, &b, 1, MSG_DONTWAIT) < 0;
}

// What the RK3568's JPEG encoder reads of NV12 whose chroma starts right after
// its lines: 16-line blocks of both.
static_assert(hal::jpeg_input_size(1920, 1080) >= 1920 * 1080 + 1920 * 1088 / 2, "1080 lines: read as 1088");
static_assert(hal::jpeg_input_size(1920, 1080) >= 1920 * 1088, "and so is the luma");
static_assert(hal::jpeg_input_size(1280, 720) == 1280 * 720 * 3 / 2, "720 lines are whole blocks");

int main() {
    const std::string path = "/tmp/usb_video_test." + std::to_string(getpid());
    dvr::UsbVideo u(std::unique_ptr<hal::JpegEncoder>(new FakeJpeg), path, 1000);
    std::atomic<int> want{-1}, held{0};
    u.on_want([&](bool on) { want = on; });
    check(u.start(), "start");
    static uint8_t pic[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    int me = 0, other = 0;
    auto offer = [&](int i, const void* owner) {
        held++;
        u.offer(owner, &pic[i], 1920, 1080, 77, [&] { held--; });
    };

    check(!u.ready(), "no computer: nothing wanted");
    offer(1, &me);
    check(held == 0, "no computer: let go at once");

    int fd = dial(path);
    check(soon([&] { return want == 1; }), "connected: wanted");
    offer(1, &me);
    check(held == 0 && quiet(fd), "no credit: let go, nothing sent");

    credit(fd);
    check(soon([&] { return u.wants_first(); }), "a first picture is due");
    offer(2, &me);
    check(picture(fd) == 2, "the picture");
    check(!u.wants_first(), "the first one is out");
    check(soon([&] { return held == 0; }) && !u.ready(), "let go, the credit used");

    // Two credits; three pictures while the first is encoded: the last of them.
    g_encode_ms = 80;
    credit(fd, 2);
    check(soon([&] { return u.ready(); }), "credits");
    std::this_thread::sleep_for(20ms);
    offer(3, &me);
    std::this_thread::sleep_for(30ms);
    check(u.ready() && !u.ready(true), "one held: no second from a recording");
    offer(4, &me); offer(5, &me); offer(6, &me);
    check(held == 2, "one being read, the newest behind it");
    check(picture(fd) == 3 && picture(fd) == 6, "the newest, not the queue");
    check(quiet(fd) && held == 0, "no more");

    // detach() during an encode, and with one waiting.
    credit(fd, 2);
    check(soon([&] { return u.ready(); }), "credits");
    std::this_thread::sleep_for(20ms);
    offer(1, &me);
    std::this_thread::sleep_for(30ms);
    offer(2, &me);
    u.detach(&other);
    check(held == 2, "another's detach leaves them");
    u.detach(&me);
    check(held == 0, "none held once detach() is back");
    check(picture(fd) == 1, "the one being read goes out");

    // The computer goes with a picture on its way; it comes back.
    offer(3, &me);
    close(fd);
    check(soon([&] { return want == 0; }), "closed: not wanted");
    check(soon([&] { return held == 0; }), "closed: all let go");
    g_encode_ms = 0;
    fd = dial(path);
    credit(fd);
    check(soon([&] { return want == 1 && u.wants_first(); }), "again");
    offer(4, &me);
    check(picture(fd) == 4, "again, the picture");

    // Not reading: given up, not waited for for ever.
    credit(fd, 4);
    check(soon([&] { return u.ready(); }), "credits");
    for (int i = 0; i < 100 && want == 1; i++) { offer(5, &me); std::this_thread::sleep_for(20ms); }
    check(want == 0 && held == 0, "one that does not read is dropped");
    close(fd);

    // No encoder: said, and the connection closed.
    g_no_encoder = true;
    dvr::UsbVideo n(std::unique_ptr<hal::JpegEncoder>(new FakeJpeg), path + "n", 1000);
    check(n.start(), "start");
    fd = dial(path + "n");
    credit(fd);
    check(soon([&] { return n.ready(); }), "credit");
    held++;
    n.offer(&me, &pic[1], 1280, 720, 77, [&] { held--; });
    check(picture(fd) == -1 && n.failed() && !n.ready() && held == 0, "no encoder: closed and said");
    n.stop();
    u.stop();
    check(access(path.c_str(), F_OK) != 0, "the socket goes");
    puts("PASS: usb video hands over the newest picture per credit and lets every buffer go");
    return 0;
}
