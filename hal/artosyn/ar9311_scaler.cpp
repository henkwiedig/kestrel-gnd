#include "hal/artosyn/ar9311_scaler.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace hal {
namespace {
constexpr uint32_t kSrc = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
constexpr uint32_t kDst = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;

int xioctl(int fd, unsigned long op, void* arg) {
    int r;
    do r = ioctl(fd, op, arg); while (r < 0 && errno == EINTR);
    return r;
}
}  // namespace

void Ar9311Scaler::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    in_ = out_ = {};
}

// The buffer's layout as the format, the picture in it as the rectangle.
bool Ar9311Scaler::set_side(uint32_t type, Side& s) {
    v4l2_format f{};
    f.type = type;
    auto& p = f.fmt.pix_mp;
    p.pixelformat = V4L2_PIX_FMT_YUV420;
    const uint32_t width = s.at.x + uint32_t(s.width);
    p.width = width;
    p.height = s.at.rows;
    p.num_planes = 1;
    p.plane_fmt[0].bytesperline = s.stride;
    p.colorspace = V4L2_COLORSPACE_REC709;
    p.quantization = V4L2_QUANTIZATION_LIM_RANGE;
    if (xioctl(fd_, VIDIOC_S_FMT, &f) != 0) return false;
    if (p.pixelformat != V4L2_PIX_FMT_YUV420 || p.width != width || p.height != s.at.rows ||
        p.plane_fmt[0].bytesperline != s.stride) {
        errno = EINVAL;
        return false;
    }
    s.size = p.plane_fmt[0].sizeimage;
    v4l2_selection r{};
    r.type = type == kSrc ? V4L2_BUF_TYPE_VIDEO_OUTPUT : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    r.target = type == kSrc ? V4L2_SEL_TGT_CROP : V4L2_SEL_TGT_COMPOSE;
    const v4l2_rect want = {int(s.at.x), int(s.at.y), uint32_t(s.width), uint32_t(s.height)};
    r.r = want;
    if (xioctl(fd_, VIDIOC_S_SELECTION, &r) != 0) return false;
    if (memcmp(&r.r, &want, sizeof(want))) {
        errno = EINVAL;
        return false;
    }
    return true;
}

bool Ar9311Scaler::open(const Side& in, const Side& out) {
    close();
    in_ = in;
    out_ = out;
    const std::string dev = find_video_device("ar9311-scaler");
    const char* step = "no device";
    const auto fail = [&] {
        fprintf(stderr, "scaler: %s: %s\n", step, strerror(errno));
        close();
        return false;
    };
    errno = ENODEV;
    fd_ = dev.empty() ? -1 : ::open(dev.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) return fail();
    step = "sizes";
    if (!set_side(kSrc, in_) || !set_side(kDst, out_)) return fail();
    for (uint32_t type : {kSrc, kDst}) {
        v4l2_requestbuffers rb{};
        rb.count = 1;
        rb.type = type;
        rb.memory = V4L2_MEMORY_DMABUF;
        step = "buffers";
        if (xioctl(fd_, VIDIOC_REQBUFS, &rb) != 0 || rb.count < 1) return fail();
        int t = int(type);
        step = "start";
        if (xioctl(fd_, VIDIOC_STREAMON, &t) != 0) return fail();
    }
    return true;
}

bool Ar9311Scaler::scale(const DmaPicture& in, const DmaPicture& out) {
    const Side a{in.width, in.height, in.stride[0], 0, place(in)}, b{out.width, out.height, out.stride[0], 0, place(out)};
    if (!a.at.rows || !b.at.rows) { errno = EINVAL; return false; }
    if ((fd_ < 0 || !(a == in_) || !(b == out_)) && !open(a, b)) return false;
    v4l2_plane sp{}, dp{};
    v4l2_buffer s{}, d{};
    const auto fill = [](v4l2_buffer& q, v4l2_plane& p, uint32_t type, int fd, uint32_t size, uint32_t used) {
        p.m.fd = fd;
        p.length = size;
        p.bytesused = used;
        q.type = type;
        q.memory = V4L2_MEMORY_DMABUF;
        q.index = 0;
        q.m.planes = &p;
        q.length = 1;
    };
    fill(s, sp, kSrc, in.fd, in_.size, in_.size);
    fill(d, dp, kDst, out.fd, out_.size, 0);
    bool ok = xioctl(fd_, VIDIOC_QBUF, &d) == 0 && xioctl(fd_, VIDIOC_QBUF, &s) == 0;
    if (ok) {
        // The driver gives a frame up after 500 ms.
        pollfd p{fd_, POLLIN, 0};
        int r;
        do r = poll(&p, 1, 1000); while (r < 0 && errno == EINTR);
        if (r == 0) errno = ETIMEDOUT;
        ok = r > 0 && xioctl(fd_, VIDIOC_DQBUF, &d) == 0 && xioctl(fd_, VIDIOC_DQBUF, &s) == 0;
        if (ok && (d.flags & V4L2_BUF_FLAG_ERROR)) { errno = EIO; ok = false; }
    }
    if (!ok) {
        const int e = errno;
        close();   // nothing left queued
        errno = e;
    }
    return ok;
}

}  // namespace hal
