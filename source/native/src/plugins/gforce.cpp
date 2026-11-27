// G-Force: friction circle, live lateral / longitudinal g, session peaks, time above 0.5 g and all-time records.
// Data comes from iDrive's own Car Data Service (driving.acceleration, ~11 updates/s), no worker and no OBD cable.
// The CDS callbacks only parse and store (no I/O); drawing and saving run on the app's own 100 ms timer.
#include "plugin_factory.h"
#include "gauge_core.h"
#include "gforce_assets.h"
#include "gforce_logic.h"
#include <stdio.h>
#include <string.h>

namespace {
const unsigned kPollKey = 0x47464f52u;   // 'GFOR'
const char kRecordsFile[] = "/var/opt/hmi/data/ID5/GForce.records";   // outside Plugins: survives a reinstall
const char kSettingsFile[] = "/var/opt/hmi/data/ID5/GForce.prefs";
const char kAccelerationProperty[] = "driving.acceleration";
const char kSpeedProperty[] = "driving.speedActual";
const uint64_t kSubscribeAfterMs = 1500;   // as NBT-AAD: not inside onInit
const uint64_t kStaleMs = 1000;
const uint64_t kSaveEveryMs = 30000;       // records improve many times per corner; save at most this often
const uint64_t kMessageMs = 4000;
const unsigned kTrail = 20;                // 2 s at 10 frames/s

size_t readSmall(const char* path, unsigned char* data, size_t capacity) {
    FILE* file = fopen(path, "rb");
    if (!file) return 0;
    size_t length = fread(data, 1, capacity, file);
    if (fgetc(file) != EOF || ferror(file)) length = 0;
    fclose(file);
    return length;
}

void narrow(const bmw::BasicString<unsigned short>& value, char* text, size_t size) {
    const unsigned short* p = value.raw();
    size_t n = 0;
    while (p && p[n] && n + 1 < size) { text[n] = p[n] < 0x80 ? static_cast<char>(p[n]) : '?'; ++n; }
    text[n] = 0;
}

void gText(int cg, char* out, size_t size) {
    if (cg <= 0) snprintf(out, size, "-.--");
    else snprintf(out, size, "%.2f g", cg / 100.0);
}
}

class GForce : public bmw::PluginApp {
    typedef bmw::Delegate<bool, const bmw::Parcel&> Action;
    typedef bmw::Delegate<bool, const bmw::BasicString<unsigned short>&> CdsHandler;

    unsigned generation_;
    bool visible_, subscribed_;
    volatile bool records_dirty_;   // set by the CDS callback, saved by the timer
    bool settings_dirty_, save_now_;
    uint64_t init_ms_, saved_ms_, message_until_;
    // written by the CDS callbacks (aligned 32/64-bit stores), read by the timer
    volatile int raw_lat_, raw_lon_, speed_;   // speed_ -1 = not reported yet
    volatile uint64_t sample_ms_;
    int ema_lat_, ema_lon_;                     // raw cg * 256, ~1.5 s average for "Set zero"
    GfSettings settings_;
    GfSession session_;
    GfPeaks records_;
    int trail_columns_[kTrail], trail_rows_[kTrail];
    unsigned trail_count_;
    unsigned char shown_cells_[kGfCells * kGfCells];
    char shown_text_[kGfTextModels][96];
    char message_[96];

    void postPoll() {
        bmw::Parcel data;
        data.writeUInt32(kPollKey);
        data.writeUInt32(generation_);
        post(bmw::Message(0x40000003u, data), visible_ ? 100u : 500u);
    }

    void text(unsigned model, const char* value) {
        char* shown = shown_text_[model - kGfTextModelBase];
        if (!strcmp(shown, value)) return;
        snprintf(shown, sizeof shown_text_[0], "%s", value);
        updateModel(model, bmw::BasicString<char>(value));
    }

    void say(const char* message) {
        snprintf(message_, sizeof message_, "%s", message);
        message_until_ = bd_mono_ms() + kMessageMs;
        if (visible_) draw(bd_mono_ms());
    }

    void saveRecords() {
        unsigned char data[kGfRecordBytes];
        gfEncodeRecords(records_, data);
        records_dirty_ = false;
        gfSaveBytes(kRecordsFile, data, sizeof data);
        saved_ms_ = bd_mono_ms();
    }
    void saveSettings() {
        unsigned char data[kGfSettingsBytes];
        gfEncodeSettings(settings_, data);
        settings_dirty_ = false;
        gfSaveBytes(kSettingsFile, data, sizeof data);
    }

    bool live(uint64_t now) const {
        const uint64_t at = sample_ms_;
        return at && at <= now && now - at < kStaleMs;
    }

    // ---- CDS callbacks: parse, filter, store. No I/O, no drawing.
    bool onAcceleration(const bmw::BasicString<unsigned short>& value) {
        char json[128];
        narrow(value, json, sizeof json);
        int raw_lat, raw_lon;
        if (!gfParseAcceleration(json, raw_lat, raw_lon)) return true;
        const uint64_t now = bd_mono_ms();
        if (!sample_ms_) { ema_lat_ = raw_lat * 256; ema_lon_ = raw_lon * 256; }
        ema_lat_ += (raw_lat * 256 - ema_lat_) / 16;
        ema_lon_ += (raw_lon * 256 - ema_lon_) / 16;
        raw_lat_ = raw_lat;
        raw_lon_ = raw_lon;
        sample_ms_ = now;
        if (gfTracking(speed_)) {
            int lat, lon;
            gfCorrect(settings_, raw_lat, raw_lon, lat, lon);
            gfTrack(session_, lat, lon, now);
            if (gfMergePeaks(records_, session_.peak)) records_dirty_ = true;
        } else {
            session_.last_ms = 0;
        }
        return true;
    }
    bool onSpeed(const bmw::BasicString<unsigned short>& value) {
        char json[64];
        narrow(value, json, sizeof json);
        int centi;
        if (gfParseCenti(json, "speedActual", centi) && centi >= 0) speed_ = centi / 100;
        return true;
    }

    void subscribe() {
        CdsHandler handler;
        handler.m_obj = this;
        handler.m_exec = &CdsHandler::execImpl<GForce, &GForce::onAcceleration>;
        bmw::BasicString<char> acceleration(kAccelerationProperty);
        cdsAddPropertyChangedEventHandler(acceleration, 0u, handler);
        handler.m_exec = &CdsHandler::execImpl<GForce, &GForce::onSpeed>;
        bmw::BasicString<char> speed(kSpeedProperty);
        cdsAddPropertyChangedEventHandler(speed, 0u, handler);
        subscribed_ = true;
    }

    // ---- screen
    void drawCircle(uint64_t now) {
        if (live(now)) {
            int lat, lon, column, row;
            gfCorrect(settings_, raw_lat_, raw_lon_, lat, lon);
            gfGridPosition(lat, lon, column, row);
            for (unsigned i = (trail_count_ < kTrail ? trail_count_ : kTrail - 1); i > 0; --i) {
                trail_columns_[i] = trail_columns_[i - 1];
                trail_rows_[i] = trail_rows_[i - 1];
            }
            trail_columns_[0] = column;
            trail_rows_[0] = row;
            if (trail_count_ < kTrail) ++trail_count_;
        } else {
            trail_count_ = 0;
        }
        unsigned char cells[kGfCells * kGfCells];
        gfCells(trail_columns_, trail_rows_, trail_count_, cells);
        for (unsigned i = 0; i < sizeof cells; ++i) {
            if (cells[i] == shown_cells_[i]) continue;
            updateModel(kGfCellModelBase + i, bmw::ImageID(kGfCellImageBase + cells[i]));
            shown_cells_[i] = cells[i];
        }
    }

    void draw(uint64_t now) {
        drawCircle(now);
        const bool on = live(now);
        char line[96], value[32];
        int lat = 0, lon = 0;
        gfCorrect(settings_, raw_lat_, raw_lon_, lat, lon);
        if (on) {
            snprintf(line, sizeof line, "%.2f g  %s", (lat < 0 ? -lat : lat) / 100.0,
                     lat > 2 ? "LEFT" : lat < -2 ? "RIGHT" : "");
            text(kGfModelLateral, line);
            snprintf(line, sizeof line, "%.2f g  %s", (lon < 0 ? -lon : lon) / 100.0,
                     lon > 2 ? "ACCEL" : lon < -2 ? "BRAKE" : "");
            text(kGfModelLongitudinal, line);
        } else {
            text(kGfModelLateral, "--");
            text(kGfModelLongitudinal, "--");
        }
        const int* session = &session_.peak.accel;
        const int* records = &records_.accel;
        for (unsigned i = 0; i < 5; ++i) {
            gText(session[i], value, sizeof value);
            text(kGfModelSession + i, value);
            gText(records[i], value, sizeof value);
            text(kGfModelRecord + i, value);
        }
        const unsigned seconds = session_.above_ms / 1000u;
        snprintf(line, sizeof line, "Above 0.5 g  %u:%02u", seconds / 60u, seconds - seconds / 60u * 60u);
        text(kGfModelAbove, line);

        if (now < message_until_) text(kGfModelStatus, message_);
        else if (!subscribed_) text(kGfModelStatus, "Connecting to car data");
        else if (!on) text(kGfModelStatus, "No acceleration data from the car");
        else if (speed_ < 0) text(kGfModelStatus, "No speed from the car yet: peaks paused");
        else if (speed_ == 0) text(kGfModelStatus, "Stopped: peaks paused");
        else text(kGfModelStatus, "Live");

        // raw values and calibration, for checking the sign convention on a drive
        if (on) snprintf(line, sizeof line, "Raw %+.2f / %+.2f   Zero %+.2f / %+.2f%s%s", raw_lat_ / 100.0,
                         raw_lon_ / 100.0, settings_.zero_lateral / 100.0, settings_.zero_longitudinal / 100.0,
                         settings_.swap_lateral ? "   L/R swapped" : "",
                         settings_.swap_longitudinal ? "   Accel/brake swapped" : "");
        else snprintf(line, sizeof line, "Zero %+.2f / %+.2f%s%s", settings_.zero_lateral / 100.0,
                      settings_.zero_longitudinal / 100.0, settings_.swap_lateral ? "   L/R swapped" : "",
                      settings_.swap_longitudinal ? "   Accel/brake swapped" : "");
        text(kGfModelInfo, line);
    }

    // ---- HMI events and option buttons
    bool visibility(const bmw::Parcel& event) {
        bool show;
        if (!event.readBool(show) || show == visible_) return true;
        visible_ = show;
        trail_count_ = 0;
        if (show) draw(bd_mono_ms());
        else save_now_ = true;   // the timer saves, not this HMI callback
        return true;
    }
    void resetSession() { memset(&session_, 0, sizeof session_); }
    bool onResetSession(const bmw::Parcel&) { resetSession(); say("Session peaks reset"); return true; }
    bool onResetRecords(const bmw::Parcel&) {
        memset(&records_, 0, sizeof records_);
        records_dirty_ = save_now_ = true;
        say("All-time records reset");
        return true;
    }
    bool onSetZero(const bmw::Parcel&) {
        if (!live(bd_mono_ms())) { say("No acceleration data: zero not set"); return true; }
        if (speed_ > 0) { say("Stop the car on level ground to set zero"); return true; }
        settings_.zero_lateral = (ema_lat_ + (ema_lat_ < 0 ? -128 : 128)) / 256;
        settings_.zero_longitudinal = (ema_lon_ + (ema_lon_ < 0 ? -128 : 128)) / 256;
        settings_dirty_ = true;
        resetSession();
        say("Zero set, session peaks reset");
        return true;
    }
    bool onSwapLateral(const bmw::Parcel&) {
        settings_.swap_lateral = !settings_.swap_lateral;
        settings_dirty_ = true;
        resetSession();
        say(settings_.swap_lateral ? "Left / right swapped, session reset" : "Left / right normal, session reset");
        return true;
    }
    bool onSwapLongitudinal(const bmw::Parcel&) {
        settings_.swap_longitudinal = !settings_.swap_longitudinal;
        settings_dirty_ = true;
        resetSession();
        say(settings_.swap_longitudinal ? "Accel / brake swapped, session reset" : "Accel / brake normal, session reset");
        return true;
    }

public:
    GForce(bmw::IDispatcher& d, bmw::BasicString<char> name, unsigned maj, unsigned min,
           bmw::RHMIInterfaceVersion version, const bmw::Bundle& cfg, const bmw::Bundle& res)
        : PluginApp(d, name, maj, min, version, cfg, res), generation_(0), visible_(false), subscribed_(false),
          records_dirty_(false), settings_dirty_(false), save_now_(false), init_ms_(0), saved_ms_(0), message_until_(0), raw_lat_(0), raw_lon_(0), speed_(-1),
          sample_ms_(0), ema_lat_(0), ema_lon_(0), trail_count_(0) {
        memset(&settings_, 0, sizeof settings_);
        memset(&session_, 0, sizeof session_);
        memset(&records_, 0, sizeof records_);
        memset(shown_cells_, 0, sizeof shown_cells_);
        memset(shown_text_, 0, sizeof shown_text_);
        message_[0] = 0;
    }
    virtual ~GForce() {
        if (subscribed_) {
            bmw::BasicString<char> acceleration(kAccelerationProperty), speed(kSpeedProperty);
            cdsRemovePropertyChangedEventHandler(acceleration);
            cdsRemovePropertyChangedEventHandler(speed);
        }
    }
    virtual bool onFinalize() {
        ++generation_;
        visible_ = false;
        if (records_dirty_) saveRecords();   // last chance: the timer stops with finalize
        if (settings_dirty_) saveSettings();
        return true;
    }
    virtual bool onInit() {
        ++generation_;
        visible_ = false;
        init_ms_ = saved_ms_ = bd_mono_ms();
        unsigned char data[16];
        size_t length = readSmall(kRecordsFile, data, sizeof data);
        GfPeaks saved = records_;
        if (length && gfDecodeRecords(data, length, saved)) gfMergePeaks(records_, saved);
        length = readSmall(kSettingsFile, data, sizeof data);
        if (length) gfDecodeSettings(data, length, settings_);

        Action action;
        action.m_obj = this;
        action.m_exec = &Action::execImpl<GForce, &GForce::visibility>;
        addHandler(kGfState, 11u, action);
        action.m_exec = &Action::execImpl<GForce, &GForce::onResetSession>;
        addHandler(kGfActionResetSession, action);
        action.m_exec = &Action::execImpl<GForce, &GForce::onResetRecords>;
        addHandler(kGfActionResetRecords, action);
        action.m_exec = &Action::execImpl<GForce, &GForce::onSetZero>;
        addHandler(kGfActionSetZero, action);
        action.m_exec = &Action::execImpl<GForce, &GForce::onSwapLateral>;
        addHandler(kGfActionSwapLateral, action);
        action.m_exec = &Action::execImpl<GForce, &GForce::onSwapLongitudinal>;
        addHandler(kGfActionSwapLongitudinal, action);
        postPoll();
        return true;
    }
    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kPollKey) return PluginApp::invokeDataUpdate(key, data);
        unsigned generation;
        if (!data.readUInt32(generation)) return false;
        if (generation != generation_) return true;
        const uint64_t now = bd_mono_ms();
        if (!subscribed_ && now - init_ms_ >= kSubscribeAfterMs) subscribe();
        if (records_dirty_ && (save_now_ || now - saved_ms_ >= kSaveEveryMs)) saveRecords();
        if (settings_dirty_) saveSettings();
        save_now_ = false;
        if (visible_) draw(now);
        postPoll();
        return true;
    }
};

extern "C" {
PluginAppInfo pluginAppInfo = {1, "GForce", "owner-development", 1, create_app<GForce>, destroy_app};
}
