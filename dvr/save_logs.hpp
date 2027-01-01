#pragma once
// SYSTEM > Save Logs: the logs of this receiver and, where the radio fetched
// them, of the air unit, as one .tar.gz beside the recordings, for a bug
// report. A background shell packs it, after everything else (nice): the
// receiver only starts it and reads its one status line.
//
// In it: ground/ - kestrel-gnd's output (this run, the one before), the
// radio's logs, the kernel's, fpvos-diag's report, what the system is doing
// now, and the newest three of SYSTEM > Debug's logs on the card with the
// newest one's radio frames; air.tar.gz - the air unit's own (kestrel-air
// ground/logs.c) - or air-missing.txt, why not. The logs are linked, not
// copied: /tmp is RAM. Hardware addresses and the USB serial number are
// blanked in the reports made here; the settings file is left out.
#include "base/sd_log.hpp"
#include "base/shell.hpp"

#include <cstdio>
#include <ctime>
#include <string>
#include <unistd.h>

namespace dvr::save_logs {

inline constexpr const char* kStatus = "/run/kestrel-save-logs.status";
inline constexpr const char* kAir = "/tmp/kestrel-air-logs.tar.gz";   // the radio leaves it here

// $1 the recordings' folder, $2 the file's name, $3 why there is none of the
// air unit's ("": there is). busybox's tools only.
inline constexpr const char* kScript = R"SH(
s=/run/kestrel-save-logs.status; a=/tmp/kestrel-air-logs.tar.gz
d=/tmp/kestrel-save-logs; g=$d/ground; o=$1/$2
rm -rf "$d"; mkdir -p "$g" || { echo "failed no memory for it" >$s; exit; }
first() { n=$1; shift; for f; do [ -f "$f" ] && { ln -s "$f" "$g/$n"; return; }; done; }
first kestrel-gnd.log /run/kestrel-gnd/current.log /var/log/kestrel-gnd.log
first kestrel-gnd.previous.log /run/kestrel-gnd/previous.log /var/log/kestrel-gnd.log.prev
first kestrel-gnd.first.log /var/log/kestrel-gnd.log.first
first radio-boot.log /var/log/ar8030-boot.log
first radio-chip.log /var/log/ar8030-chip.log
i=0
for f in $(ls -t "$1" | grep -E '^fpvOS_[0-9_]+\.log$' | head -n 3); do
	ln -s "$1/$f" "$g/card-$f"
	r=${f%.log}.frames.csv
	[ $i = 0 ] && [ -f "$1/$r" ] && ln -s "$1/$r" "$g/card-$r"
	i=1
done
clean() { sed -E 's/([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}/xx:xx:xx:xx:xx:xx/g; s/serial=[^ ]*/serial=-/g'; }
{
	echo "== date"; date; echo "== uptime"; cat /proc/uptime /proc/loadavg; uname -a
	echo "== version"; cat /etc/fpvos-version /etc/os-release 2>/dev/null
	echo "== memory"; cat /proc/meminfo; echo "== mounts"; df
	echo "== interrupts"; cat /proc/interrupts; echo "== top"; top -b -n 1
	echo "== interrupts, a second later"; sleep 1; cat /proc/interrupts
	for f in /sys/kernel/debug/wave5/state /sys/kernel/debug/clk/clk_summary; do
		[ -r $f ] && { echo "== $f"; cat $f; }
	done
} 2>&1 | clean >"$g/system.txt"
dmesg 2>&1 | clean >"$g/dmesg.txt"
command -v fpvos-diag >/dev/null && fpvos-diag 2>&1 | clean >"$g/diag.txt"
if [ -z "$3" ] && [ -s $a ]; then ln -s $a $d/air.tar.gz; else echo "${3:-not fetched}" >$d/air-missing.txt; fi
e=$(tar -C "$d" -chf - . 2>/dev/null | { gzip || echo 1 >&3; } 3>&1 >"$o.part")
if [ -z "$e" ] && gzip -t "$o.part" 2>/dev/null && mv "$o.part" "$o" && sync; then
	echo "ok $2" >$s
else
	rm -f "$o.part"; echo "failed the card is full or cannot be written" >$s
fi
rm -rf "$d" $a
)SH";

// Starts it; what it will be called, or "" when it did not start.
inline std::string start(const std::string& dir, const std::string& air_missing) {
    sd_log::flush();   // the session's log on the card, whole up to now
    char name[64];
    const time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    strftime(name, sizeof name, "fpvOS_logs_%Y%m%d_%H%M%S.tar.gz", &lt);
    auto quoted = [](const std::string& s) {
        std::string q = "'";
        for (char c : s) { if (c == '\'') q += "'\\''"; else q += c; }
        return q + "'";
    };
    FILE* f = fopen(kStatus, "we");
    if (!f) return {};
    fputs("running\n", f);
    fclose(f);
    // The card let go of by the shell's own folder too: cd /.
    const std::string command = "cd /; nice -n 19 sh -c " + quoted(kScript) + " save-logs " + quoted(dir) + " " +
                                name + " " + quoted(air_missing) + " </dev/null >/dev/null 2>&1 &";
    if (run_shell(command.c_str()) != 0) { unlink(kStatus); return {}; }
    return name;
}

// The flow's (ui/save_logs_flow.hpp).
struct Helper {
    static bool on_card(const std::string& dir) { return sd_log::on_card(dir); }
    static std::string start(const std::string& dir, const std::string& air_missing) { return save_logs::start(dir, air_missing); }
    // "running", "ok <name>", "failed <why>"; "" none.
    static std::string status() {
        FILE* f = fopen(kStatus, "re");
        if (!f) return {};
        char line[200] = {};
        if (!fgets(line, sizeof(line), f)) line[0] = '\0';
        fclose(f);
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        return s;
    }
};

}  // namespace dvr::save_logs
