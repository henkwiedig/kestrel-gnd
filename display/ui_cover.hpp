#pragma once
// Where the UI has anything to show, for whoever blends it himself (the USB
// camera's compositor, app/usb_camera.hpp): a grid of tiles over the UI, and
// a few rectangles around the ones in use. Blending costs by the pixel, and
// most of a flight's HUD is empty.
#include <algorithm>
#include <cstdint>
#include <vector>
#include "base/damage.hpp"

namespace display {

class UiCover {
public:
    static constexpr int kTileW = 64, kTileH = 32;
    bool valid() const { return valid_; }
    void invalidate() { valid_ = false; }
    // Looks at the tiles the changed rows touch (all of them when not valid).
    void update(const uint32_t* argb, int w, int h, const base::DamageRows& dirty) {
        if (!valid_ || w != w_ || h != h_) {
            w_ = w; h_ = h;
            cols_ = (w + kTileW - 1) / kTileW; rows_ = (h + kTileH - 1) / kTileH;
            used_.assign(size_t(cols_) * size_t(rows_), 0);
            for (int r = 0; r < rows_; ++r) scan(argb, r, 0, cols_);
            valid_ = true;
            return;
        }
        for (int r = 0; r < rows_; ++r) {
            int left = w, right = 0;
            for (int y = r * kTileH; y < std::min(h, (r + 1) * kTileH); ++y) {
                const auto& [a, b] = dirty.rows()[size_t(y)];
                if (a < b) { left = std::min(left, a); right = std::max(right, b); }
            }
            if (left < right) scan(argb, r, left / kTileW, (right + kTileW - 1) / kTileW);
        }
    }
    // At most `most` rectangles, none over another (they would be blended
    // twice), around every tile in use.
    std::vector<base::Damage> rects(size_t most) const {
        std::vector<Box> out;
        std::vector<uint8_t> left = used_;
        std::vector<int> todo;
        for (int i = 0; i < cols_ * rows_; ++i) {
            if (!left[size_t(i)]) continue;
            Box b{i % cols_, i / cols_, i % cols_ + 1, i / cols_ + 1};
            left[size_t(i)] = 0;
            todo.assign(1, i);
            while (!todo.empty()) {
                const int x = todo.back() % cols_, y = todo.back() / cols_;
                todo.pop_back();
                b = join(b, {x, y, x + 1, y + 1});
                const int near[4][2] = {{x - 1, y}, {x + 1, y}, {x, y - 1}, {x, y + 1}};
                for (const auto& n : near) {
                    if (n[0] < 0 || n[1] < 0 || n[0] >= cols_ || n[1] >= rows_) continue;
                    const int k = n[1] * cols_ + n[0];
                    if (left[size_t(k)]) { left[size_t(k)] = 0; todo.push_back(k); }
                }
            }
            out.push_back(b);
        }
        // Those that overlap first, then the pairs that add the least, until few enough.
        while (out.size() > 1) {
            size_t bi = 0, bj = 0;
            int best = -1;
            bool over = false;
            for (size_t i = 0; i < out.size(); ++i)
                for (size_t j = i + 1; j < out.size(); ++j) {
                    const Box &a = out[i], &b = out[j];
                    const bool o = a.x1 < b.x2 && b.x1 < a.x2 && a.y1 < b.y2 && b.y1 < a.y2;
                    const int add = std::max(0, area(join(a, b)) - area(a) - area(b));
                    if (best < 0 || (o && !over) || (o == over && add < best)) { best = add; over = o; bi = i; bj = j; }
                }
            if (!over && out.size() <= std::max<size_t>(most, 1) && best > 0) break;
            out[bi] = join(out[bi], out[bj]);
            out.erase(out.begin() + long(bj));
        }
        std::vector<base::Damage> px;
        for (const Box& b : out) {
            const int x = b.x1 * kTileW, y = b.y1 * kTileH;
            px.push_back({x, y, std::min(w_, b.x2 * kTileW) - x, std::min(h_, b.y2 * kTileH) - y});
        }
        return px;
    }
private:
    struct Box { int x1, y1, x2, y2; };
    static Box join(Box a, Box b) {
        return {std::min(a.x1, b.x1), std::min(a.y1, b.y1), std::max(a.x2, b.x2), std::max(a.y2, b.y2)};
    }
    static int area(Box b) { return (b.x2 - b.x1) * (b.y2 - b.y1); }
    void scan(const uint32_t* argb, int r, int c1, int c2) {
        for (int c = c1; c < std::min(c2, cols_); ++c) {
            const int x = c * kTileW, n = std::min(kTileW, w_ - x);
            uint32_t any = 0;
            for (int y = r * kTileH; y < std::min(h_, (r + 1) * kTileH) && !(any >> 24); ++y) {
                const uint32_t* p = argb + size_t(y) * size_t(w_) + x;
                for (int i = 0; i < n; ++i) any |= p[i];
            }
            used_[size_t(r) * size_t(cols_) + size_t(c)] = any >> 24 ? 1 : 0;
        }
    }
    int w_ = 0, h_ = 0, cols_ = 0, rows_ = 0;
    bool valid_ = false;
    std::vector<uint8_t> used_;
};

}  // namespace display
