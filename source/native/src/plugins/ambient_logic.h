#ifndef AMBIENT_LOGIC_H
#define AMBIENT_LOGIC_H

// Ambient: the ambient light's colour slot chosen by driving mode, or by hand. Pure logic, host-tested
// (tests/test_ambient.cpp); the plugin (ambient.cpp) feeds it CDS texts and sends what next() returns.
//
// comfort.ambientColour (libhmiremoting CCdsPropertyAmbientColour, car-verified 2026-11-27):
//   {"ambientColour":{"brightnessOffset":%d,"hueAngle":%u,"hueLayer1":%u,"hueLayer2":%u,"hueLayer3":%u,
//                     "menu":%u,"mode":%u,"dimOnDrive":%u}}
// "menu" is the colour slot of iDrive's own menu. A change arrives as two updates: the new menu with the OLD hue,
// then the new hue. Writes echo the latest status with only menu/hueAngle changed (_setAsync adds back the +127
// that onStatus subtracts from brightnessOffset). The head unit has no slot->hue table (searched HmiMain3D and
// libhmiremoting), so a slot can only be set once its hue has been seen in a status.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

namespace ambient {

const unsigned kNone = 0xff;       // no slot / "Leave as is"
const unsigned kSlots = 15;        // menu 0..14; 15 (0xf) is the "not filled" value
const unsigned kNoHue = 0xffff;
const unsigned kInvalidHue = 0xfff;
const uint32_t kGapMs = 2000;      // at most one write per 2 s
enum { SPORT, COMFORT, ECO, MODES };

// Integer after "<key>": in text; false when missing.
inline bool intField(const char* text, const char* key, long& out) {
    char pat[40];
    if (snprintf(pat, sizeof pat, "\"%s\"", key) >= (int)sizeof pat) return false;
    const char* p = strstr(text, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') ++p;
    if (!(*p == '-' || (*p >= '0' && *p <= '9'))) return false;
    out = strtol(p, 0, 10);
    return true;
}

struct Status {
    long brightnessOffset, hue, layer1, layer2, layer3, menu, mode, dim;
};

// All eight keys or nothing: a write is built from this, so a partial status must never be used.
inline bool parseStatus(const char* text, Status& s) {
    if (!text || !strstr(text, "\"ambientColour\"")) return false;
    Status t;
    if (!(intField(text, "brightnessOffset", t.brightnessOffset) && intField(text, "hueAngle", t.hue) &&
          intField(text, "hueLayer1", t.layer1) && intField(text, "hueLayer2", t.layer2) &&
          intField(text, "hueLayer3", t.layer3) && intField(text, "menu", t.menu) &&
          intField(text, "mode", t.mode) && intField(text, "dimOnDrive", t.dim)))
        return false;
    s = t;
    return true;
}

inline bool validSlot(long menu) { return menu >= 0 && menu < (long)kSlots; }
inline bool validHue(long hue) { return hue >= 0 && hue < (long)kInvalidHue; }

inline int buildStatus(char* out, size_t n, const Status& s, unsigned menu, unsigned hue) {
    return snprintf(out, n, "{\"ambientColour\":{\"brightnessOffset\":%ld,\"hueAngle\":%u,\"hueLayer1\":%ld,"
                    "\"hueLayer2\":%ld,\"hueLayer3\":%ld,\"menu\":%u,\"mode\":%ld,\"dimOnDrive\":%ld}}",
                    s.brightnessOffset, hue, s.layer1, s.layer2, s.layer3, menu, s.mode, s.dim);
}

// driving.mode ({"mode":%d}, 15 = not valid) / driving.mode35up (63 = not valid): FES VehicleDynamicSwitchHMI.
// ponytail: numbering inferred from iDrive 7's FES enum (1-3 Sport, 4-6 Comfort, 7-9 Eco Pro); fits the two
// values seen on cars (4 at start = Comfort; Supra 4 -> 3 on a Sport press). Other values are ignored. The raw
// number is on the app's status line, so a wrong guess shows; fix the table here if it does.
inline int modeCategory(long raw) {
    if (raw >= 1 && raw <= 3) return SPORT;
    if (raw >= 4 && raw <= 6) return COMFORT;
    if (raw >= 7 && raw <= 9) return ECO;
    return -1;
}

struct Settings {
    bool follow;
    unsigned char choice[MODES];   // slot per driving mode, kNone = leave as is
    unsigned char own, ours;       // the driver's own slot; the slot a driving mode set and still shows
    unsigned short hue[kSlots];    // learned hue per slot, kNoHue = never seen

    Settings() : follow(true), own(kNone), ours(kNone) {
        for (unsigned i = 0; i < MODES; ++i) choice[i] = kNone;
        for (unsigned i = 0; i < kSlots; ++i) hue[i] = kNoHue;
        hue[3] = 0;     // car-verified slots of this G30 (bronze coded to red, white, blue)
        hue[7] = 120;
        hue[8] = 232;
    }

    enum { BYTES = 2 + 1 + MODES + 2 + 2 * kSlots };
    void store(unsigned char* d) const {
        d[0] = 'A'; d[1] = 1; d[2] = follow;
        for (unsigned i = 0; i < MODES; ++i) d[3 + i] = choice[i];
        d[3 + MODES] = own; d[4 + MODES] = ours;
        for (unsigned i = 0; i < kSlots; ++i) { d[5 + MODES + 2 * i] = hue[i] & 0xff; d[6 + MODES + 2 * i] = hue[i] >> 8; }
    }
    bool load(const unsigned char* d, size_t n) {
        if (n != BYTES || d[0] != 'A' || d[1] != 1 || d[2] > 1) return false;
        Settings t;
        t.follow = d[2] != 0;
        for (unsigned i = 0; i < MODES; ++i) t.choice[i] = d[3 + i];
        t.own = d[3 + MODES]; t.ours = d[4 + MODES];
        for (unsigned i = 0; i < kSlots; ++i) {
            const unsigned h = d[5 + MODES + 2 * i] | d[6 + MODES + 2 * i] << 8;
            if (validHue(h)) t.hue[i] = h;       // keep the built-in hue when nothing was learned
        }
        for (unsigned i = 0; i < MODES; ++i) if (t.choice[i] != kNone && !validSlot(t.choice[i])) return false;
        if ((t.own != kNone && !validSlot(t.own)) || (t.ours != kNone && !validSlot(t.ours))) return false;
        *this = t;
        return true;
    }
};

class Logic {
public:
    Settings settings;
    Status status;
    bool haveStatus, dirty;
    int category;           // current driving mode, -1 = none yet
    long rawMode;
    unsigned want;          // slot waiting for the write gate
    const char* note;       // why the last request was not sent, for the status line

    Logic() : haveStatus(false), dirty(false), category(-1), rawMode(-1), want(kNone), note(""), wrote_(false), pending_(false), last_(0), sent_(kNone) {}

    // A comfort.ambientColour status. Returns true when it was valid.
    bool onStatus(const Status& s, uint32_t now) {
        if (!validSlot(s.menu)) return false;
        const bool first = !haveStatus;
        const bool changed = pending_;
        pending_ = false;
        status = s;
        haveStatus = true;
        // Last value wins: the first update of a change pairs the new slot with the old hue, the second fixes it.
        if (validHue(s.hue) && settings.hue[s.menu] != s.hue) { settings.hue[s.menu] = (unsigned short)s.hue; dirty = true; }
        // Not ours: the driver chose it (iDrive's menu or this app). The echo of a write we sent just before the
        // current one (two mode changes within the gap) is not the driver's.
        const bool echo = wrote_ && (unsigned)s.menu == sent_ && now - last_ < 3 * kGapMs;
        if ((unsigned)s.menu != settings.ours && !echo) {
            if (settings.own != s.menu || settings.ours != kNone) dirty = true;
            settings.own = (unsigned char)s.menu;
            settings.ours = kNone;
        }
        if (first && changed) follow();   // a real mode change seen before the first status waits for it
        return true;
    }

    // A driving.mode / driving.mode35up value; invalid ones (15, 63, error JSON) map to no category.
    void onMode(long raw) {
        rawMode = raw;                  // shown even when not mapped, so the car's numbering can be checked
        const int c = modeCategory(raw);
        if (c < 0) return;
        if (c == category) return;
        const bool baseline = category < 0;
        category = c;
        if (baseline) return;           // the first mode after start is only recorded, never written
        if (!haveStatus) pending_ = true;
        follow();
    }

    // "Pick colour" by hand: the driver's own from now.
    void pick(unsigned slot) {
        if (!validSlot(slot)) return;
        settings.own = (unsigned char)slot;
        settings.ours = kNone;
        dirty = true;
        request(slot);
    }

    void choose(int mode, unsigned slot) {
        if (mode < 0 || mode >= MODES || (slot != kNone && !validSlot(slot))) return;
        settings.choice[mode] = (unsigned char)slot;
        dirty = true;
        if (mode == category) follow();
    }

    void setFollow(bool on) {
        settings.follow = on;
        dirty = true;
        if (!on && settings.ours != kNone) want = kNone;   // a mode write waiting for the gap is dropped
        follow();
    }

    // The slot to write now, or kNone; wait = ms until the gate opens when something is still wanted.
    unsigned next(uint32_t now, uint32_t& wait) {
        wait = 0;
        if (want == kNone || !haveStatus) return kNone;
        if (want == (unsigned)status.menu) { want = kNone; return kNone; }
        if (settings.hue[want] == kNoHue) { note = "That colour is not learned yet: choose it once in iDrive's own menu"; want = kNone; return kNone; }
        if (wrote_ && now - last_ < kGapMs) { wait = kGapMs - (now - last_); return kNone; }
        wrote_ = true;
        last_ = now;
        sent_ = want;
        const unsigned slot = want;
        want = kNone;
        note = "";
        return slot;
    }

private:
    bool wrote_, pending_;
    uint32_t last_;
    unsigned sent_;

    void request(unsigned slot) { want = slot; }

    void follow() {
        if (!settings.follow || category < 0 || !haveStatus) return;
        const unsigned c = settings.choice[category];
        if (c != kNone) {
            if ((unsigned)status.menu != c && settings.ours != c) { settings.ours = (unsigned char)c; dirty = true; }
            request(c);
        } else if (settings.ours != kNone && settings.own != kNone) {
            // "Leave as is": the driver's own colour back. Also replaces a mode write still waiting for the gap.
            settings.ours = kNone;
            dirty = true;
            request(settings.own);
        }
    }
};

} // namespace ambient

#endif
