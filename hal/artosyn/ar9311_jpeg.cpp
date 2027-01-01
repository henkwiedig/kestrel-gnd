#include "hal/artosyn/ar9311_jpeg.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "hal/artosyn/ar9311_ge2d_uapi.h"

namespace hal {
namespace {
constexpr auto kSrc = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
constexpr auto kDst = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
// The most a JPEG can take: twice what the camera aims at, and what USB
// carries at 30 a second (~490 KB) fits. Larger fails, and comes smaller next.
constexpr uint32_t kJpegBytes = 512 * 1024;
constexpr int kMinQuality = 30, kMaxQuality = 92;

int xioctl(int fd, unsigned long op, void* arg) {
    int r;
    do r = ioctl(fd, op, arg); while (r < 0 && errno == EINTR);
    return r;
}
}  // namespace

std::string find_video_device(const char* want) {
    DIR* d = opendir("/sys/class/video4linux");
    if (!d) return {};
    std::string found;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "video", 5)) continue;
        char path[300], name[128] = {};
        snprintf(path, sizeof(path), "/sys/class/video4linux/%s/name", e->d_name);
        FILE* f = fopen(path, "re");
        if (!f) continue;
        const bool got = fgets(name, sizeof(name), f) != nullptr;
        fclose(f);
        if (got && strstr(name, want)) { found = std::string("/dev/") + e->d_name; break; }
    }
    closedir(d);
    return found;
}

std::string Ar9311Jpeg::find_device() { return find_video_device("ar9311-jpeg"); }

bool Ar9311Jpeg::set_quality(int q) {
    v4l2_control c{};
    c.id = V4L2_CID_JPEG_COMPRESSION_QUALITY;
    c.value = q;
    if (xioctl(fd_, VIDIOC_S_CTRL, &c) != 0) return false;
    quality_ = q;
    return true;
}

bool Ar9311Jpeg::open(int width, int height) {
    close();
    std::lock_guard<std::mutex> lk(m_);
    const std::string dev = find_device();
    const char* step = "no device";
    const auto fail = [&] {
        fprintf(stderr, "jpeg: %s: %s\n", step, strerror(errno));
        return false;
    };
    fd_ = dev.empty() ? -1 : ::open(dev.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) return fail();
    v4l2_format o{}, j{};
    o.type = kSrc;
    auto& op = o.fmt.pix_mp;
    op.pixelformat = V4L2_PIX_FMT_YUV420;
    op.width = uint32_t(width);
    op.height = uint32_t(height);
    op.num_planes = 1;
    op.plane_fmt[0].bytesperline = uint32_t(width);
    // The screen's: the driver makes JPEG's full range of it.
    op.colorspace = V4L2_COLORSPACE_REC709;
    op.quantization = V4L2_QUANTIZATION_LIM_RANGE;
    step = "input format";
    if (xioctl(fd_, VIDIOC_S_FMT, &o) != 0) return fail();
    width_ = width;
    height_ = height;
    coded_ = int(op.height);
    stride_ = int(op.plane_fmt[0].bytesperline);
    input_size_ = op.plane_fmt[0].sizeimage;
    j.type = kDst;
    j.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_JPEG;
    j.fmt.pix_mp.num_planes = 1;
    j.fmt.pix_mp.plane_fmt[0].sizeimage = kJpegBytes;
    step = "JPEG format";
    if (xioctl(fd_, VIDIOC_S_FMT, &j) != 0) return fail();
    v4l2_requestbuffers rb{};
    rb.count = kBuffers;
    rb.type = kSrc;
    rb.memory = V4L2_MEMORY_MMAP;
    step = "input buffers";
    if (xioctl(fd_, VIDIOC_REQBUFS, &rb) != 0 || rb.count < uint32_t(kBuffers)) return fail();
    for (int i = 0; i < kBuffers; ++i) {
        v4l2_exportbuffer e{};
        e.type = kSrc;
        e.index = uint32_t(i);
        e.flags = O_RDWR | O_CLOEXEC;
        step = "input buffer export";
        if (xioctl(fd_, VIDIOC_EXPBUF, &e) != 0) return fail();
        in_[i].fd = e.fd;
    }
    // Cached: the picture is copied out of it.
    v4l2_create_buffers cb{};
    cb.count = 1;
    cb.memory = V4L2_MEMORY_MMAP;
    cb.format = j;
    cb.flags = V4L2_MEMORY_FLAG_NON_COHERENT;
    step = "JPEG buffer";
    if (xioctl(fd_, VIDIOC_CREATE_BUFS, &cb) != 0 || cb.count < 1) return fail();
    out_index_ = cb.index;
    v4l2_plane pl{};
    v4l2_buffer b{};
    b.type = kDst;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = out_index_;
    b.m.planes = &pl;
    b.length = 1;
    if (xioctl(fd_, VIDIOC_QUERYBUF, &b) != 0) return fail();
    void* map = mmap(nullptr, pl.length, PROT_READ, MAP_SHARED, fd_, pl.m.mem_offset);
    if (map == MAP_FAILED) return fail();
    out_ = {map, pl.length};
    int src = kSrc, dst = kDst;
    step = "start";
    if (xioctl(fd_, VIDIOC_STREAMON, &src) != 0 || xioctl(fd_, VIDIOC_STREAMON, &dst) != 0) return fail();
    return set_quality(quality_);
}

void Ar9311Jpeg::close() {
    std::lock_guard<std::mutex> lk(m_);
    for (Input& i : in_)
        if (i.fd >= 0) { ::close(i.fd); i.fd = -1; }
    if (out_.map) munmap(out_.map, out_.size);
    out_ = {};
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

DmaPicture Ar9311Jpeg::input(int i) const {
    DmaPicture p;
    p.fd = in_[i].fd;
    p.width = width_;
    p.height = height_;
    const uint32_t luma = uint32_t(stride_) * uint32_t(coded_);
    p.offset[1] = luma;
    p.offset[2] = luma + luma / 4;
    p.stride[0] = uint32_t(stride_);
    p.stride[1] = p.stride[2] = uint32_t(stride_) / 2;
    return p;
}

bool Ar9311Jpeg::encode(void* buffer, size_t target, const std::function<void(const uint8_t*, size_t)>& sink) {
    std::lock_guard<std::mutex> lk(m_);
    if (fd_ < 0) return false;
    v4l2_plane sp{}, dp{};
    v4l2_buffer s{}, d{};
    d.type = kDst;
    d.memory = V4L2_MEMORY_MMAP;
    d.index = out_index_;
    d.m.planes = &dp;
    d.length = 1;
    s.type = kSrc;
    s.memory = V4L2_MEMORY_MMAP;
    s.index = uint32_t(static_cast<Input*>(buffer) - in_);
    s.m.planes = &sp;
    s.length = 1;
    sp.bytesused = uint32_t(input_size_);
    if (xioctl(fd_, VIDIOC_QBUF, &d) != 0) return false;
    if (xioctl(fd_, VIDIOC_QBUF, &s) != 0) return false;
    pollfd p{fd_, POLLIN, 0};
    int r;
    do r = poll(&p, 1, 1000); while (r < 0 && errno == EINTR);
    if (r <= 0 || xioctl(fd_, VIDIOC_DQBUF, &d) != 0 || xioctl(fd_, VIDIOC_DQBUF, &s) != 0) return false;
    const bool ok = !(d.flags & V4L2_BUF_FLAG_ERROR) && dp.bytesused;
    if (ok) sink(static_cast<const uint8_t*>(out_.map), dp.bytesused);
    // Down at once when too large, up a step at a time when well under.
    const size_t bytes = ok ? dp.bytesused : kJpegBytes;
    const int q = quality_;
    int next = q;
    if (bytes > target) next = std::max(kMinQuality, q - std::clamp(int(20 * (bytes - target) / target) + 1, 1, 15));
    else if (bytes < target * 85 / 100) next = std::min(kMaxQuality, q + 1);
    if (next != q) set_quality(next);
    return ok;
}

bool Ar9311Ge2d::open() {
    close();
    fd_ = ::open(kDevice, O_RDWR | O_CLOEXEC);
    if (fd_ < 0) fprintf(stderr, "compositor: %s: %s\n", kDevice, strerror(errno));
    return fd_ >= 0;
}
void Ar9311Ge2d::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

bool Ar9311Ge2d::draw(const DmaPicture* video, const DmaPicture& ui, const std::vector<base::Damage>& rects,
                      const DmaPicture& out) {
    const auto image = [](const DmaPicture& p, uint32_t format) {
        ar_ge2d_image g{};
        for (int i = 0; i < 3; ++i) {
            g.fd[i] = p.fd;
            g.offset[i] = p.offset[i];
            g.stride[i] = p.stride[i];
        }
        g.width = uint32_t(p.width);
        g.height = uint32_t(p.height);
        g.format = format;
        return g;
    };
    ar_ge2d_compose c{};
    c.version = AR_GE2D_ABI_VERSION;
    if (video) c.video = image(*video, AR_GE2D_YUV420);
    else c.flags = AR_GE2D_IN_PLACE;
    c.output = image(out, AR_GE2D_YUV420);
    for (const base::Damage& r : rects) {
        if (c.count == AR_GE2D_MAX_OVERLAYS) return false;
        ar_ge2d_overlay& o = c.overlays[c.count++];
        o.image = image(ui, AR_GE2D_ARGB8888);
        o.src_x = o.dst_x = uint32_t(r.x);
        o.src_y = o.dst_y = uint32_t(r.y);
        o.width = uint32_t(r.width);
        o.height = uint32_t(r.height);
    }
    return fd_ >= 0 && ioctl(fd_, AR_GE2D_COMPOSE, &c) == 0;   // not again after a signal: it may have run
}

}  // namespace hal
