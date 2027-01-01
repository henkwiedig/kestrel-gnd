// Which buffers the AR9311's scaler can read or write (hal::Ar9311Scaler::place).
#include <cstdio>
#include "hal/artosyn/ar9311_scaler.hpp"

static int bad = 0;
static void check(const char* what, hal::Ar9311Scaler::Place got, uint32_t rows, uint32_t x = 0, uint32_t y = 0) {
    if (got.rows == rows && got.x == x && got.y == y) return;
    printf("FAIL %s: %u rows from %u,%u, not %u from %u,%u\n", what, got.rows, got.x, got.y, rows, x, y);
    bad++;
}

int main() {
    const auto picture = [](int w, int h, uint32_t stride, uint32_t rows, uint32_t x = 0, uint32_t y = 0) {
        hal::DmaPicture p;
        p.width = w;
        p.height = h;
        p.stride[0] = stride;
        p.stride[1] = p.stride[2] = stride / 2;
        const uint32_t chroma = y / 2 * (stride / 2) + x / 2;
        p.offset[0] = y * stride + x;
        p.offset[1] = stride * rows + chroma;
        p.offset[2] = stride * rows * 5 / 4 + chroma;
        return p;
    };
    using S = hal::Ar9311Scaler;
    check("1080p, 1088 rows", S::place(picture(1920, 1080, 1920, 1088)), 1088);
    check("720p", S::place(picture(1280, 720, 1280, 720)), 720);
    check("720p, longer rows", S::place(picture(1280, 720, 1344, 736)), 736);
    check("4:3, its first rows not shown", S::place(picture(1920, 1080, 1920, 1456, 0, 180)), 1456, 0, 180);
    check("a window in it", S::place(picture(1280, 720, 1344, 752, 32, 16)), 752, 32, 16);
    check("a window past its rows", S::place(picture(1280, 720, 1280, 720, 0, 2)), 0);
    check("a window past its columns", S::place(picture(1280, 720, 1280, 752, 2, 0)), 0);
    check("too few rows", S::place(picture(1280, 720, 1280, 704)), 0);
    check("rows too short", S::place(picture(1280, 720, 1248, 720)), 0);
    check("odd stride", S::place(picture(1280, 720, 1288, 720)), 0);
    auto p = picture(1280, 720, 1280, 720);
    p.offset[0] = 64;
    check("luma moved, chroma not", S::place(p), 0);
    p = picture(1280, 720, 1280, 720);
    p.offset[2] += 4096;
    check("a gap between the chroma planes", S::place(p), 0);
    p = picture(1280, 720, 1280, 720);
    p.stride[1] = p.stride[2] = 1280;
    check("chroma at the luma's stride", S::place(p), 0);
    check("nothing", S::place({}), 0);
    puts(bad ? "FAIL" : "PASS");
    return bad != 0;
}
