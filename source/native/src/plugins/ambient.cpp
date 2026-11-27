// Ambient: the ambient light's colour by driving mode (Sport / Comfort / Eco Pro, each a colour slot or "Leave as
// is" = the driver's own colour back), and a colour picked by hand. Everything goes through iDrive's in-process Car
// Data Service: comfort.ambientColour (read and write, car-verified 2026-11-27 by NbtAad), driving.mode and
// driving.mode35up (read; which one a car publishes depends on its variant, this G30 sends mode35up).
// Nothing here blocks: CDS callbacks, buttons and posted messages only update state; the write gate and the
// preferences save run from posted messages. Decisions live in ambient_logic.h (host-tested).
#include "plugin_factory.h"
#include <stdio.h>
#include <unistd.h>
#include "ambient_logic.h"
#include <time.h>

namespace {
const char kPreferences[] = "/var/opt/hmi/data/ID5/Ambient.prefs";
const char kColourProperty[] = "comfort.ambientColour";
const char* const kModeProperties[] = {"driving.mode", "driving.mode35up"};
const unsigned kSubscribeKey = 0x414d4231u, kGateKey = 0x414d4232u, kSaveKey = 0x414d4233u;
const unsigned kSubscribeMs = 1000u, kSaveMs = 3000u;
const char* const kModeNames[] = {"Sport", "Comfort", "Eco Pro"};
const unsigned kRows = 17;   // per page: 0 leave as is, 1 the colour showing now, 2+n colour slot n
const unsigned kRowBase = 110;   // row action = kRowBase + kRows * page + row (110..177; make_ambient.py)

uint32_t nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint32_t>(ts.tv_sec * 1000u + ts.tv_nsec / 1000000);
}

// UTF-16 CDS text -> ASCII (the JSON is ASCII).
void narrow(const bmw::BasicString<unsigned short>& value, char* out, size_t n) {
    const unsigned short* p = value.raw();
    size_t i = 0;
    while (p && p[i] && i + 1 < n) { out[i] = p[i] < 0x80 ? static_cast<char>(p[i]) : '?'; ++i; }
    out[i] = 0;
}

void slotName(unsigned slot, char* out, size_t n) {
    static const char* const known[ambient::kSlots] = {0, 0, 0, "bronze", 0, 0, 0, "white", "blue"};
    if (slot == ambient::kNone) snprintf(out, n, "leave as is");
    else if (slot < ambient::kSlots && known[slot]) snprintf(out, n, "%u (%s)", slot, known[slot]);
    else snprintf(out, n, "%u", slot);
}
}

class Ambient : public bmw::PluginApp {
    typedef bmw::Delegate<bool, const bmw::Parcel&> Action;
    typedef bmw::Delegate<bool, const bmw::BasicString<unsigned short>&> CdsHandler;

    ambient::Logic logic_;
    unsigned generation_;
    bool gatePending_, savePending_;
    char shown_[5][320];

    void postKey(unsigned key, unsigned delay) {
        bmw::Parcel data;
        data.writeUInt32(key);
        data.writeUInt32(generation_);
        post(bmw::Message(0x40000003u, data), delay);
    }

    void label(unsigned index, const char* text) {
        if (!strcmp(shown_[index], text)) return;
        snprintf(shown_[index], sizeof shown_[index], "%s", text);
        updateModel(50u + index, bmw::BasicString<char>(text));
    }

    void refresh() {
        const ambient::Settings& s = logic_.settings;
        char showing[24] = "unknown", mode[40] = "unknown", choice[3][24], text[320];
        if (logic_.haveStatus) slotName(static_cast<unsigned>(logic_.status.menu), showing, sizeof showing);
        if (logic_.rawMode >= 0) {
            const int c = ambient::modeCategory(logic_.rawMode);
            snprintf(mode, sizeof mode, "%ld (%s)", logic_.rawMode, c >= 0 ? kModeNames[c] :
                     logic_.rawMode == 15 || logic_.rawMode == 63 ? "not valid" : "not mapped");
        }
        for (unsigned g = 0; g < ambient::MODES; ++g) slotName(s.choice[g], choice[g], sizeof choice[g]);
        snprintf(text, sizeof text, "Driving mode: %s. Colour showing: %s. Follow driving mode: %s.\n"
                 "Sport: %s. Comfort: %s. Eco Pro: %s.%s%s", mode, showing, s.follow ? "on" : "off",
                 choice[0], choice[1], choice[2], *logic_.note ? "\n" : "", logic_.note);
        label(0, text);
        for (unsigned g = 0; g < ambient::MODES; ++g) {
            snprintf(text, sizeof text, "%s colour: %s. Showing now: %s.%s%s", kModeNames[g], choice[g], showing,
                     *logic_.note ? "\n" : "", logic_.note);
            label(1 + g, text);
        }
        snprintf(text, sizeof text, "Showing now: %s. Colours appear here once iDrive has shown them.%s%s", showing,
                 *logic_.note ? "\n" : "", logic_.note);
        label(4, text);
    }

    void send(unsigned slot) {
        char json[256];
        ambient::buildStatus(json, sizeof json, logic_.status, slot, logic_.settings.hue[slot]);
        unsigned short wide[sizeof json];
        size_t i = 0;
        for (; json[i]; ++i) wide[i] = static_cast<unsigned char>(json[i]);
        wide[i] = 0;
        bmw::BasicString<char> property(kColourProperty);
        bmw::BasicString<unsigned short> value(wide);
        cdsSetPropertyAsync(property, value, 0, 0);
    }

    // After every event: one write if the gate allows, one deferred retry, one deferred save.
    void flush() {
        uint32_t wait;
        const unsigned slot = logic_.next(nowMs(), wait);
        if (slot != ambient::kNone) send(slot);
        if (wait && !gatePending_) { gatePending_ = true; postKey(kGateKey, wait); }
        if (logic_.dirty && !savePending_) { savePending_ = true; postKey(kSaveKey, kSaveMs); }
        refresh();
    }

    void save() {
        unsigned char data[ambient::Settings::BYTES];
        logic_.settings.store(data);
        // No fsync (it can wait on flash): a lost save after a power cut only costs the last change.
        static const char temporary[] = "/var/opt/hmi/data/ID5/Ambient.prefs.tmp";
        FILE* file = fopen(temporary, "wb");
        if (!file) return;
        const bool written = fwrite(data, 1, sizeof data, file) == sizeof data;
        if (fclose(file) == 0 && written && rename(temporary, kPreferences) == 0) logic_.dirty = false;
        else unlink(temporary);
    }

    void load() {
        FILE* file = fopen(kPreferences, "rb");
        if (!file) return;
        unsigned char data[ambient::Settings::BYTES + 1];
        const size_t n = fread(data, 1, sizeof data, file);
        fclose(file);
        logic_.settings.load(data, n);
    }

    bool onColour(const bmw::BasicString<unsigned short>& value) {
        char text[320];
        narrow(value, text, sizeof text);
        ambient::Status s;
        if (ambient::parseStatus(text, s)) logic_.onStatus(s, nowMs());
        flush();
        return true;
    }

    bool onMode(const bmw::BasicString<unsigned short>& value) {
        char text[64];
        narrow(value, text, sizeof text);
        long raw;
        if (ambient::intField(text, "mode", raw)) logic_.onMode(raw);   // 15 / 63 / {"error":..} map to nothing
        flush();
        return true;
    }

    void subscribe() {
        CdsHandler handler;
        handler.m_obj = this;
        handler.m_exec = &CdsHandler::execImpl<Ambient, &Ambient::onColour>;
        bmw::BasicString<char> colour(kColourProperty);
        cdsAddPropertyChangedEventHandler(colour, 0, handler);
        handler.m_exec = &CdsHandler::execImpl<Ambient, &Ambient::onMode>;
        for (unsigned i = 0; i < 2; ++i) {
            bmw::BasicString<char> mode(kModeProperties[i]);
            cdsAddPropertyChangedEventHandler(mode, 0, handler);
        }
    }

    bool onFollow(const bmw::Parcel&) {
        logic_.note = "";
        logic_.setFollow(!logic_.settings.follow);
        flush();
        return true;
    }

    template <unsigned Id> bool onRow(const bmw::Parcel&) {
        const unsigned page = (Id - kRowBase) / kRows, row = (Id - kRowBase) % kRows;
        unsigned slot = row >= 2 ? row - 2 : ambient::kNone;
        logic_.note = "";
        if (row == 1) {
            if (!logic_.haveStatus) logic_.note = "No colour reported by the car yet";
            else slot = static_cast<unsigned>(logic_.status.menu);
        }
        if (slot != ambient::kNone && logic_.settings.hue[slot] == ambient::kNoHue) {
            logic_.note = "That colour is not learned yet: choose it once in iDrive's own menu";
        } else if (page == 3) {
            logic_.pick(slot);
        } else if (row != 1 || slot != ambient::kNone) {
            logic_.choose(static_cast<int>(page), slot);
        }
        flush();
        return true;
    }

public:
    Ambient(bmw::IDispatcher& d, bmw::BasicString<char> name, unsigned maj, unsigned min,
            bmw::RHMIInterfaceVersion version, const bmw::Bundle& cfg, const bmw::Bundle& res)
        : PluginApp(d, name, maj, min, version, cfg, res), generation_(0), gatePending_(false), savePending_(false) {
        for (unsigned i = 0; i < 5; ++i) shown_[i][0] = 0;
        load();
    }

    virtual bool onFinalize() {
        ++generation_;
        gatePending_ = savePending_ = false;
        if (logic_.dirty) save();
        return true;
    }

    virtual bool onInit() {
        ++generation_;
        gatePending_ = savePending_ = false;
        Action action;
        action.m_obj = this;
        action.m_exec = &Action::execImpl<Ambient, &Ambient::onFollow>;
        addHandler(20, action);
        typedef bool (*Handler)(void*, const bmw::Parcel&);
#define ROW(id) &Action::execImpl<Ambient, &Ambient::onRow<id> >
#define PAGE(b) ROW(b), ROW(b + 1), ROW(b + 2), ROW(b + 3), ROW(b + 4), ROW(b + 5), ROW(b + 6), ROW(b + 7), \
        ROW(b + 8), ROW(b + 9), ROW(b + 10), ROW(b + 11), ROW(b + 12), ROW(b + 13), ROW(b + 14), ROW(b + 15), ROW(b + 16)
        static const Handler rows[4][kRows] = {{PAGE(110)}, {PAGE(127)}, {PAGE(144)}, {PAGE(161)}};
#undef PAGE
#undef ROW
        for (unsigned page = 0; page < 4; ++page)
            for (unsigned row = page == 3 ? 2 : 0; row < kRows; ++row) {   // the Pick page has no rows 0 and 1
                action.m_exec = rows[page][row];
                addHandler(kRowBase + kRows * page + row, action);
            }
        for (unsigned i = 0; i < 5; ++i) shown_[i][0] = 0;
        refresh();
        postKey(kSubscribeKey, kSubscribeMs);   // like SecurityMenu / NbtAad: subscribe ~1 s after onInit
        return true;
    }

    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kSubscribeKey && key != kGateKey && key != kSaveKey) return PluginApp::invokeDataUpdate(key, data);
        unsigned generation;
        if (!data.readUInt32(generation)) return false;
        if (generation != generation_) return true;
        if (key == kSubscribeKey) subscribe();
        else if (key == kGateKey) { gatePending_ = false; flush(); }
        else { savePending_ = false; if (logic_.dirty) save(); }
        return true;
    }
};

extern "C" {
PluginAppInfo pluginAppInfo = {1, "Ambient", "owner-development", 1, create_app<Ambient>, destroy_app};
}
