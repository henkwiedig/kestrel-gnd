#pragma once
// SYSTEM > Save Logs' air side: a kestrel-air's own logs, which it keeps in
// RAM only, fetched over the control socket (sky cmd 0x49, its answers 0x52;
// kestrel-air's protocol/kestrel_air.h and ground/logs.c are the other end).
// The air unit packs them into one .tar.gz, then gives it a piece at a time,
// each asked for here: one request on its way at a time, asked again when its
// answer does not come, so neither the flight controller's OSD on the same
// socket nor the video waits on it. Only the arithmetic: the link sends what
// next() says and hands in every byte the socket brought.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "radio/ar8030_sky.hpp"
#include "system/air/unit.hpp"

namespace radio {

// Where the link leaves the archive (= dvr::save_logs::kAir, which packs it).
inline constexpr const char* kAirLogsFile = "/tmp/kestrel-air-logs.tar.gz";

class AirLogsFetch {
public:
    static constexpr uint8_t  kMsg = 0x52;              // its answers
    static constexpr int      kPiece = 900;             // one ground read and the chip's 2 KB buffer hold it
    static constexpr uint32_t kMaxBytes = 4u << 20;     // no archive is bigger (logs.c)
    static constexpr uint64_t kPollMs = 500;            // how far the packing is
    static constexpr uint64_t kRetryMs = 300;           // a piece that did not come
    static constexpr uint64_t kSilentMs = 8000;         // no answer at all: given up
    static constexpr uint64_t kPackMs = 90000;          // packing, at most

    // token: the menu's, not 0. Another one under way is dropped.
    void start(uint32_t token, uint64_t now_ms) {
        *this = AirLogsFetch();
        s_.token = token;
        s_.step = air::LogsFetch::Packing;
        began_ = heard_ = now_ms;
    }
    void stop() { if (active()) fail(air::LogsFetch::Stopped); }
    bool active() const { return s_.step == air::LogsFetch::Packing || s_.step == air::LogsFetch::Reading; }
    const air::LogsFetch& state() const { return s_; }
    // The archive, once state() is Done.
    const std::vector<uint8_t>& archive() const { return data_; }
    void clear_archive() { std::vector<uint8_t>().swap(data_); }

    // The payload to send now with cmd 0x49, if any (11 bytes).
    bool next(uint64_t now_ms, uint8_t out[11]) {
        if (!active()) return false;
        if (now_ms - heard_ >= kSilentMs) { fail(answered_ ? air::LogsFetch::Lost : air::LogsFetch::NoAnswer); return false; }
        const bool packing = s_.step == air::LogsFetch::Packing;
        if (packing && now_ms - began_ >= kPackMs) { fail(air::LogsFetch::Failed); return false; }
        if (asked_ && now_ms - asked_ms_ < (packing ? kPollMs : kRetryMs)) return false;
        asked_ = true;
        asked_ms_ = now_ms;
        request(packing ? 1 : 2, uint32_t(data_.size()), packing ? 0 : kPiece, out);
        return true;
    }
    // The last word, once Done: the air unit can drop its archive.
    void done_request(uint8_t out[11]) const { request(3, 0, 0, out); }

    // What the control socket brought: its frames put together across reads.
    void bytes(const uint8_t* b, size_t n, uint64_t now_ms) {
        if (!active()) return;
        rx_.insert(rx_.end(), b, b + n);
        size_t i = 0;
        while (rx_.size() - i >= 6) {
            const uint8_t* f = rx_.data() + i;
            if (f[0] != 0xFE || f[1] != 0xA5 || uint8_t(f[3] + f[4] + f[5]) != f[2]) { i++; continue; }
            const size_t body = size_t((f[4] | (f[5] << 8)) >> 4), len = 6 + body + 5;
            if (rx_.size() - i < len) break;             // the rest is still on its way
            uint32_t want;
            std::memcpy(&want, f + len - 4, 4);
            if (sky::Proto::crc32c(f, len - 4) != want) { i++; continue; }
            if (body > 1 && f[6] == kMsg) answer(f + 7, body - 1, now_ms);
            i += len;
        }
        rx_.erase(rx_.begin(), rx_.begin() + long(i));
        if (!active()) std::vector<uint8_t>().swap(rx_);
    }

private:
    void fail(air::LogsFetch::Step why) { s_.step = why; clear_archive(); }   // rx_ is being walked (bytes)
    static uint32_t le32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
    void request(uint8_t op, uint32_t offset, int want, uint8_t out[11]) const {
        out[0] = op;
        std::memcpy(out + 1, &s_.token, 4);
        std::memcpy(out + 5, &offset, 4);
        out[9] = uint8_t(want);
        out[10] = uint8_t(want >> 8);
    }
    void answer(const uint8_t* p, size_t n, uint64_t now_ms) {
        // No 0xFE in it on the way (ka_stuff): 0xFD and a byte is that byte + 0xFD.
        std::vector<uint8_t> m;
        m.reserve(n);
        for (size_t i = 0; i < n; i++) {
            if (p[i] != 0xFD) { m.push_back(p[i]); continue; }
            if (++i >= n) return;
            m.push_back(uint8_t(p[i] + 0xFD));
        }
        if (m.size() < 17 || le32(&m[1]) != s_.token || !active()) return;
        heard_ = now_ms;
        answered_ = true;
        const int st = m[0];
        if (st == 3) { fail(air::LogsFetch::Failed); return; }
        if (s_.step == air::LogsFetch::Packing) {
            if (st != 2) return;                          // packing, or busy with another's: asked again
            s_.total = le32(&m[5]);
            sum_ = le32(&m[9]);
            if (!s_.total || s_.total > kMaxBytes) { fail(air::LogsFetch::Failed); return; }
            s_.step = air::LogsFetch::Reading;
            data_.reserve(s_.total);
            asked_ = false;
            return;
        }
        if (st != 2) { fail(air::LogsFetch::Lost); return; }   // it restarted: the archive is gone
        // The piece asked for; an older one come twice is not.
        if (le32(&m[13]) != data_.size() || m.size() == 17 || m.size() - 17 > s_.total - data_.size()) return;
        data_.insert(data_.end(), m.begin() + 17, m.end());
        s_.done = uint32_t(data_.size());
        asked_ = false;                                   // the next one at once
        if (s_.done < s_.total) return;
        if (sky::Proto::crc32c(data_.data(), data_.size()) != sum_) fail(air::LogsFetch::Failed);
        else s_.step = air::LogsFetch::Done;
    }

    air::LogsFetch s_;
    std::vector<uint8_t> rx_, data_;
    uint32_t sum_ = 0;
    uint64_t began_ = 0, heard_ = 0, asked_ms_ = 0;
    bool asked_ = false, answered_ = false;
};

}  // namespace radio
