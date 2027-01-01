// SYSTEM > Save Logs' fetch (radio/air_logs.hpp) against an air unit made
// here: packing, a request or an answer lost, reads that split frames, an
// archive full of frame starts, and each way it ends without one.
#include "radio/air_logs.hpp"

#include <cstdio>
#include <functional>
#include <vector>

using radio::AirLogsFetch;
using air::LogsFetch;

static int failures = 0;
static void check(bool ok, const char* what) {
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) failures++;
}

struct AirUnit {
    std::vector<uint8_t> file;
    int packing_polls = 3;
    int state = 2;
    bool corrupt = false;
    sky::Proto proto;
    std::vector<uint8_t> answer(const uint8_t* q) {
        uint32_t token, off;
        memcpy(&token, q + 1, 4); memcpy(&off, q + 5, 4);
        const int want = q[9] | q[10] << 8;
        int st = state;
        if (q[0] == 1 && packing_polls > 0) { packing_polls--; st = 1; }
        const uint32_t total = st == 2 ? (uint32_t)file.size() : 0;
        const uint32_t crc = st == 2 ? sky::Proto::crc32c(file.data(), file.size()) ^ (corrupt ? 1 : 0) : 0;
        std::vector<uint8_t> m(17);
        m[0] = (uint8_t)st;
        memcpy(&m[1], &token, 4); memcpy(&m[5], &total, 4); memcpy(&m[9], &crc, 4); memcpy(&m[13], &off, 4);
        if (q[0] == 2 && st == 2)
            for (uint32_t i = off; i < file.size() && i < off + (uint32_t)want; i++) m.push_back(file[i]);
        std::vector<uint8_t> s;
        for (uint8_t b : m) { if (b == 0xFD || b == 0xFE) { s.push_back(0xFD); s.push_back((uint8_t)(b - 0xFD)); } else s.push_back(b); }
        for (uint8_t b : s) if (b == 0xFE) check(false, "no frame start inside an answer");
        return proto.build(AirLogsFetch::kMsg, s.data(), s.size());
    }
};

// Runs a fetch to its end on a 10 ms clock; lose(n): the n-th exchange lost.
static uint64_t run(AirLogsFetch& f, AirUnit& a, const std::function<bool(int)>& lose, size_t split) {
    uint64_t t = 1000;
    f.start(77, t);
    sky::Proto other;
    for (int n = 0; f.active() && t < 1000000; t += 10) {
        uint8_t q[11];
        if (!f.next(t, q)) continue;
        if (lose(n++)) continue;
        std::vector<uint8_t> w = other.build(0x02, (const uint8_t*)"$X>fc", 5);   // the OSD's, on the same socket
        const std::vector<uint8_t> b = a.answer(q);
        w.insert(w.end(), b.begin(), b.end());
        for (size_t i = 0; i < w.size(); i += split) f.bytes(w.data() + i, std::min(split, w.size() - i), t);
    }
    return t - 1000;
}

int main() {
    std::vector<uint8_t> file;
    for (int i = 0; i < 100000; i++) file.push_back((uint8_t)(i * 7919 >> 5));
    for (int i = 0; i < 4000; i++) { file.push_back(0xFE); file.push_back(0xA5); file.push_back(0xFD); }
    {
        AirLogsFetch f; AirUnit a; a.file = file;
        const uint64_t ms = run(f, a, [](int) { return false; }, 1024);
        check(f.state().step == LogsFetch::Done && f.archive() == file, "the archive, whole");
        printf("    %zu bytes in %llu ms at an exchange every 10 ms\n", file.size(), (unsigned long long)ms);
    }
    {
        AirLogsFetch f; AirUnit a; a.file = file;
        run(f, a, [](int n) { return n % 3 == 1; }, 100);
        check(f.state().step == LogsFetch::Done && f.archive() == file, "every third exchange lost, reads of 100 bytes");
    }
    {
        AirLogsFetch f; AirUnit a; a.file = file;
        const uint64_t ms = run(f, a, [](int) { return true; }, 1024);
        check(f.state().step == LogsFetch::NoAnswer && ms <= 8100, "an air unit that does not know it: given up after 8 s");
    }
    {
        AirLogsFetch f; AirUnit a; a.file = file;
        run(f, a, [](int n) { return n > 20; }, 1024);
        check(f.state().step == LogsFetch::Lost && f.archive().empty(), "the link lost on the way");
    }
    {
        AirLogsFetch f; AirUnit a; a.file = file; a.corrupt = true;
        run(f, a, [](int) { return false; }, 1024);
        check(f.state().step == LogsFetch::Failed, "a wrong checksum is not taken");
    }
    {
        AirLogsFetch f; AirUnit a; a.state = 3; a.packing_polls = 0;
        run(f, a, [](int) { return false; }, 1024);
        check(f.state().step == LogsFetch::Failed, "it could not pack them");
    }
    {
        AirLogsFetch f; AirUnit a; a.packing_polls = 1 << 30;
        const uint64_t ms = run(f, a, [](int) { return false; }, 1024);
        check(f.state().step == LogsFetch::Failed && ms <= 90100, "packing without end");
    }
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
