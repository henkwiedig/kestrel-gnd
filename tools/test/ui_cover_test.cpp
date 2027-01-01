// The UI's used areas (display/ui_cover.hpp): every pixel with anything in it
// is inside a rectangle, none overlap, and no more than asked for.
#undef NDEBUG
#include "display/ui_cover.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>

int main() {
    constexpr int W = 1920, H = 1080;
    std::vector<uint32_t> ui(size_t(W) * H);
    display::UiCover c;
    base::DamageRows d(W, H);
    d.all();
    c.update(ui.data(), W, H, d);
    assert(c.valid() && c.rects(8).empty());
    srand(1);
    for (int round = 0; round < 200; ++round) {
        d.clear();
        if (round % 20 == 0) { std::fill(ui.begin(), ui.end(), 0u); d.all(); }
        // A box drawn, or one cleared again (colour without alpha is nothing).
        const int w = 1 + rand() % 300, h = 1 + rand() % 90, x = rand() % (W - w), y = rand() % (H - h);
        for (int r = y; r < y + h; ++r)
            for (int k = x; k < x + w; ++k) ui[size_t(r) * W + size_t(k)] = round % 3 ? 0x01000000u : 0x00ffffffu;
        d.add({x, y, w, h});
        c.update(ui.data(), W, H, d);
        const auto rects = c.rects(8);
        assert(rects.size() <= 8);
        std::vector<uint8_t> in(ui.size());
        for (const auto& r : rects) {
            assert(r.x >= 0 && r.y >= 0 && r.x + r.width <= W && r.y + r.height <= H && !(r.x & 1) && !(r.y & 1));
            for (int yy = r.y; yy < r.y + r.height; ++yy)
                for (int xx = r.x; xx < r.x + r.width; ++xx) assert(!in[size_t(yy) * W + size_t(xx)]++);
        }
        for (size_t i = 0; i < ui.size(); ++i) assert(!(ui[i] >> 24) || in[i]);
    }
    c.invalidate();
    assert(!c.valid());
    puts("ui_cover: ok");
}
