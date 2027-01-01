#pragma once
// SYSTEM > Save Logs, the same on every receiver: OK fetches the air unit's
// logs over the radio (a kestrel-air's: air::Unit::fetch_logs), then packs
// them with this receiver's into one file on the card. With no such air unit,
// or one that does not answer, this receiver's alone, and the row says so.
// The menu can be closed meanwhile. Not armed: arming stops the fetch.
//
// Helper is what packs (dvr::save_logs::Helper; a test's own): static
// on_card(dir), start(dir, why the air unit's are missing) -> the file's
// name, status().
#include "system/air/unit.hpp"
#include "ui/backend_state.hpp"

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace kestrel_ui {
template <class Helper>
class SaveLogsFlow {
public:
    enum class Phase { Idle, Air, Packing };
    static constexpr uint64_t kPackUs = 120000000;   // packing, at most

    bool active() const { return phase_ != Phase::Idle; }
    // Files on the card are read and one is written: no format or USB Storage.
    bool packing() const { return phase_ == Phase::Packing; }
    const std::string& said() const { return said_; }

    // OK on the row. busy: why it cannot be now (recording, armed), or "".
    std::string enter(const std::string& busy, const std::string& dir, bool linked, air::Unit& unit, uint64_t now_us) {
        if (active()) throw std::runtime_error("Saving the logs");
        std::string why = busy;
        if (why.empty() && !Helper::on_card(dir)) why = "No card to save them on";
        if (!why.empty()) { said_ = why + "."; throw std::runtime_error(why); }
        said_.clear();
        dir_ = dir;
        const air::UnitState u = unit.state();
        if (!linked || !u.info.kestrel) {
            pack(!linked ? "no air unit linked" : "the air unit runs stock firmware", now_us);
            return "Saving the logs";
        }
        token_ = uint32_t(now_us) | 1u;
        got_ = {};
        phase_ = Phase::Air;
        since_us_ = now_us;
        unit.fetch_logs(token_);
        return "Fetching the air unit's logs";
    }

    // Each pass. True when it has ended (said() says how).
    bool update(bool armed, air::Unit& unit, uint64_t now_us) {
        if (phase_ == Phase::Air) {
            if (armed) {
                unit.fetch_logs(0);
                phase_ = Phase::Idle;
                said_ = "Not saved: armed.";
                return true;
            }
            const air::LogsFetch f = unit.state().logs;
            if (f.token != token_) {
                // The radio never took it (it is being brought up again).
                if (now_us - since_us_ > 15000000) { unit.fetch_logs(0); pack("the radio did not ask for them", now_us); }
                return false;
            }
            got_ = f;
            switch (f.step) {
                case air::LogsFetch::Done:     pack("", now_us); break;
                case air::LogsFetch::NoAnswer: pack("the air unit did not answer: its fpvOS may be too old", now_us); break;
                case air::LogsFetch::Lost:     pack("the link was lost", now_us); break;
                case air::LogsFetch::Failed:   pack("the air unit could not pack them", now_us); break;
                case air::LogsFetch::Stopped:  pack("the HD link was switched off", now_us); break;
                default: break;
            }
            return false;
        }
        if (phase_ != Phase::Packing || now_us < poll_us_) return false;
        poll_us_ = now_us + 500000;
        const std::string s = Helper::status();
        if (s.rfind("ok ", 0) == 0)
            said_ = "Saved: " + s.substr(3) + (missing_.empty() ? ", with the air unit's." : ". Without the air unit's: " + missing_ + ".");
        else if (s.rfind("failed ", 0) == 0) said_ = "Not saved: " + s.substr(7) + ".";
        else if (now_us - since_us_ > kPackUs) said_ = "Not saved: it took too long.";
        else return false;
        phase_ = Phase::Idle;
        printf("menu: SYSTEM > Save Logs: %s\n", said_.c_str());
        return true;
    }

    void control(BackendState& b) const {
        ReceiverControl& c = b.controls["save_logs"];
        c = {};
        c.known = c.action = true;
        c.enabled = !active();
        if (phase_ == Phase::Air)
            c.text = got_.step == air::LogsFetch::Reading && got_.total
                ? "AIR UNIT " + std::to_string(uint64_t(got_.done) * 100 / got_.total) + "%" : "AIR UNIT";
        else if (phase_ == Phase::Packing) c.text = "SAVING";
        else c.text = c.hint = "ENTER: SAVE";
        c.reason = active() ? "You can close the menu meanwhile." : said_;
    }

private:
    void pack(const std::string& missing, uint64_t now_us) {
        missing_ = missing;
        since_us_ = now_us;
        poll_us_ = now_us + 500000;
        if (Helper::start(dir_, missing).empty()) { phase_ = Phase::Idle; said_ = "Not saved: it could not be started."; return; }
        phase_ = Phase::Packing;
    }

    Phase phase_ = Phase::Idle;
    std::string dir_, missing_, said_;
    air::LogsFetch got_;
    uint32_t token_ = 0;
    uint64_t since_us_ = 0, poll_us_ = 0;
};
}  // namespace kestrel_ui
