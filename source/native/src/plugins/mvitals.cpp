// M Vitals: a sport cluster over three pages (Engine, Thermals, Fuel & ignition) with peak values.
// Car Data Service (in-process, no cable) gives rpm, torque, speed, gear, pedal, coolant/oil and outside temperature;
// everything else comes from mvitals-qnx, a separate process doing the diagnostics. CDS callbacks only store numbers
// in static words; models are updated only from the poll tick while the page is visible, and only when they change.
#include "plugin_factory.h"
#include "diagnostic_gateway.h"
#include "diagnostic_worker.h"
#include "gauge_coexistence.h"
#include "gauge_core.h"
#include <fcntl.h>
#include "mvitals_decode.h"
#include "mvitals_frame.h"
#include <math.h>
#include <stdio.h>
#include <sys/wait.h>

namespace {
const char kWorker[] = "/var/opt/hmi/data/ID5/Plugins/MVitals/mvitals-qnx";
const char kGatewayFile[] = "/var/opt/hmi/data/ID5/Plugins/MVitals/gateway-ip.txt";
const char kSaved[] = "/var/opt/hmi/data/ID5/MVitals.prefs";   // the page only; outside Plugins: survives replacing the folder
const char kSavedTemp[] = "/var/opt/hmi/data/ID5/MVitals.prefs.tmp";
const unsigned kPollKey = 0x4d565450u;                          // MVTP, private to this app
const unsigned kTiles = 8;
const unsigned kBarFirst = 62600, kBarSteps = 20, kNoBar = 62699;
const unsigned kCdsDelayMs = 1500;   // NbtAad subscribes 1.5 s after init as well

// CDS slots, stored in tenths. ponytail: plain 32-bit words, no lock; a torn value/stamp pair is one stale frame.
enum { C_RPM, C_TORQUE, C_SPEED, C_GEAR, C_PEDAL, C_COOLANT, C_OIL, C_AMBIENT, C_COUNT };
volatile int g_cdsTenths[C_COUNT];
volatile unsigned g_cdsStamp[C_COUNT];
const char* const kCdsProperties[] = {"engine.RPMSpeed", "engine.torque", "driving.speedActual", "driving.gear",
                                      "driving.acceleratorPedal", "engine.temperature", "sensors.temperatureExterior"};
const unsigned kCdsPropertyCount = sizeof kCdsProperties / sizeof kCdsProperties[0];
// Formats from libhmiremoting.so: {"RPMSpeed":%hu} {"torque":%hd} {"speedActual":%hu} {"gear":%d}
// {"acceleratorPedal":{"position":%hu,"ecoPosition":%hu}} {"temperature":{"engine":%d,"oil":%d}}
// {"temperatureExterior":%1.1f}
const struct { unsigned property; const char* key; unsigned slot; } kCdsKeys[] = {
    {0, "RPMSpeed", C_RPM}, {1, "torque", C_TORQUE}, {2, "speedActual", C_SPEED}, {3, "gear", C_GEAR},
    {4, "position", C_PEDAL}, {5, "engine", C_COOLANT}, {5, "oil", C_OIL}, {6, "temperatureExterior", C_AMBIENT},
};

// Static on purpose: a callback that arrives after the app object is gone touches no freed memory.
template <unsigned P> bool onCds(void*, const bmw::BasicString<unsigned short>& value) {
    char text[160];
    unsigned n = 0;
    const unsigned short* p = value.raw();
    while (p && p[n] && n < sizeof text - 1) { text[n] = p[n] < 0x80 ? static_cast<char>(p[n]) : '?'; ++n; }
    text[n] = 0;
    const unsigned stamp = static_cast<unsigned>(bd_mono_ms()) | 1u;
    for (unsigned i = 0; i < sizeof kCdsKeys / sizeof kCdsKeys[0]; ++i) {
        double x;
        if (kCdsKeys[i].property != P || !mv_cds_number(text, kCdsKeys[i].key, &x) || fabs(x) > 100000) continue;
        g_cdsTenths[kCdsKeys[i].slot] = static_cast<int>(floor(x * 10 + 0.5));
        g_cdsStamp[kCdsKeys[i].slot] = stamp;
    }
    return true;
}
typedef bool (*CdsStub)(void*, const bmw::BasicString<unsigned short>&);
const CdsStub kCdsStubs[] = {&onCds<0>, &onCds<1>, &onCds<2>, &onCds<3>, &onCds<4>, &onCds<5>, &onCds<6>};
typedef char cds_stub_count[sizeof kCdsStubs / sizeof kCdsStubs[0] == kCdsPropertyCount ? 1 : -1];

// Everything a tile can show. The first C_COUNT match the CDS slots.
enum { V_RPM, V_TORQUE, V_SPEED, V_GEAR, V_PEDAL, V_COOLANT, V_OIL_T, V_AMBIENT,
       V_BOOST, V_BOOST_TGT, V_LOAD_REQ, V_LOAD_ACT, V_RAIL, V_TIMING, V_IAT, V_OIL_P, V_GEARBOX, V_LAMBDA,
       V_BARO, V_IAT_RISE, V_MISFIRE, V_COUNT };
typedef char cds_values_first[V_AMBIENT + 1 == C_COUNT ? 1 : -1];
typedef char peaks_fit_mask[V_COUNT <= 32 ? 1 : -1];

struct Tile { unsigned value; const char* caption; const char* unit; int decimals; double lo, hi; };
const Tile kPages[MV_PAGES][kTiles] = {
    {{V_RPM, "Engine speed", "rpm", 0, 0, 7000}, {V_TORQUE, "Torque", "Nm", 0, 0, 450},
     {V_BOOST, "Boost", "bar", 2, 0, 1.6}, {V_SPEED, "Speed", "km/h", 0, 0, 250},
     {V_GEAR, "Gear", "", 0, 0, 0}, {V_PEDAL, "Accelerator", "%", 0, 0, 100},
     {V_OIL_P, "Oil pressure", "bar", 1, 0, 6}, {V_LOAD_ACT, "Air charge", "%", 0, 0, 180}},
    {{V_COOLANT, "Coolant", "\260C", 0, 40, 130}, {V_OIL_T, "Engine oil", "\260C", 0, 40, 150},
     {V_IAT, "Intake air", "\260C", 0, -10, 80}, {V_GEARBOX, "Gearbox oil", "\260C", 0, 20, 130},
     {V_AMBIENT, "Outside", "\260C", 1, -20, 45}, {V_IAT_RISE, "Intake over outside", "\260C", 0, 0, 50},
     {V_OIL_P, "Oil pressure", "bar", 1, 0, 6}, {V_BARO, "Barometric", "kPa", 1, 60, 110}},
    {{V_RAIL, "Rail pressure", "bar", 0, 0, 350}, {V_TIMING, "Ignition timing", "\260", 1, -10, 40},
     {V_BOOST_TGT, "Boost target", "bar", 2, 0, 1.6}, {V_BOOST, "Boost actual", "bar", 2, 0, 1.6},
     {V_LOAD_REQ, "Air charge requested", "%", 0, 0, 180}, {V_LOAD_ACT, "Air charge actual", "%", 0, 0, 180},
     {V_LAMBDA, "Lambda", "", 3, 0.7, 1.3}, {V_MISFIRE, "Misfires this drive", "", 0, 0, 20}},
};
const unsigned kMisfire[] = {MV_MIS1, MV_MIS2, MV_MIS3, MV_MIS4};

}

class MVitals : public bmw::PluginApp {
    typedef bmw::Delegate<bool, const bmw::BasicString<unsigned short>&> CdsDelegateT;
    int socket_;
    pid_t child_;
    unsigned generation_, page_;
    bool visible_, stopping_, cdsRegistered_;
    uint64_t opened_, retry_, initAt_;
    mv_frame frame_;
    unsigned savedPage_, peakHas_;   // peaks start empty on every start (not saved)
    double peak_[V_COUNT];
    char text_[3][kTiles][64];   // caption, value, sub line, as last sent
    unsigned bars_[kTiles];

    void reap() {
        if (child_ <= 0) return;
        const pid_t ended = waitpid(child_, 0, WNOHANG);
        if (ended == child_ || (ended < 0 && errno == ECHILD)) { child_ = -1; stopping_ = false; }
    }
    void stopWorker() {
        reap();
        if (child_ > 0 && !stopping_) { kill(child_, SIGTERM); stopping_ = true; }
    }
    // Called from the poll tick (a posted message), never from a CDS or action callback, and only after a page
    // change: 3 bytes to a temporary file and a rename, no fsync (a lost write just opens the Engine page).
    void savePage() {
        if (savedPage_ == page_) return;
        savedPage_ = page_;
        const unsigned char data[3] = {'M', 'V', static_cast<unsigned char>(page_)};
        const int fd = open(kSavedTemp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return;
        const bool written = write(fd, data, sizeof data) == static_cast<ssize_t>(sizeof data);
        if (close(fd) == 0 && written) (void)rename(kSavedTemp, kSaved);
        else (void)unlink(kSavedTemp);
    }
    void load() {
        unsigned char data[4] = {0, 0, 0, 0};
        const int fd = open(kSaved, O_RDONLY);
        const ssize_t n = fd >= 0 ? read(fd, data, sizeof data) : -1;
        if (fd >= 0) close(fd);
        page_ = n == 3 && data[0] == 'M' && data[1] == 'V' && data[2] < MV_PAGES ? data[2] : static_cast<unsigned>(MV_PAGE_ENGINE);
        savedPage_ = page_;
        peakHas_ = 0;
    }
    void sendPage() {
        if (socket_ < 0) return;
        const unsigned char page = static_cast<unsigned char>(page_);
        const struct sockaddr_in worker = gauge_local_address(MV_WORKER_PORT);
        (void)sendto(socket_, &page, 1, 0, reinterpret_cast<const struct sockaddr*>(&worker), sizeof worker);
    }
    void shutdown() {
        visible_ = false;
        ++generation_;
        stopWorker();
        if (socket_ >= 0) close(socket_);
        socket_ = -1;
        if (cdsRegistered_) {
            for (unsigned i = 0; i < kCdsPropertyCount; ++i) {
                bmw::BasicString<char> name(kCdsProperties[i]);
                cdsRemovePropertyChangedEventHandler(name);
            }
            cdsRegistered_ = false;
        }
    }
    void registerCds() {
        cdsRegistered_ = true;
        for (unsigned i = 0; i < kCdsPropertyCount; ++i) {
            bmw::BasicString<char> name(kCdsProperties[i]);
            CdsDelegateT handler;
            handler.m_obj = this;
            handler.m_exec = kCdsStubs[i];
            cdsAddPropertyChangedEventHandler(name, 0u, handler);
        }
    }
    void postPoll() {
        bmw::Parcel parcel;
        parcel.writeUInt32(kPollKey);
        parcel.writeUInt32(generation_);
        post(bmw::Message(0x40000003u, parcel), visible_ ? 100u : 250u);
    }

    // DME value i, fresh and from this opening of the page.
    bool dme(unsigned i, uint64_t now, double& x) const {
        const unsigned stale = i >= MV_MIS1 || i == MV_COOLANT_DME || i == MV_OIL_T_DME ? 15000u :
                               i == MV_BARO || i == MV_GEARBOX ? 12000u : 4500u;
        const uint64_t at = frame_.sample[i];
        if (!at || at < opened_ || at > now || now - at > stale) return false;
        x = frame_.value[i];
        return true;
    }
    static bool cds(unsigned slot, double lo, double hi, double& x) {
        if (!g_cdsStamp[slot]) return false;
        x = g_cdsTenths[slot] / 10.0;
        return x >= lo && x <= hi;
    }
    bool value(unsigned v, uint64_t now, double& x) const {
        double a, b;
        switch (v) {
        case V_RPM: return cds(C_RPM, 0, 9000, x);
        case V_TORQUE: return cds(C_TORQUE, -600, 1200, x);
        case V_SPEED: return cds(C_SPEED, 0, 400, x);
        case V_GEAR: return cds(C_GEAR, 0, 255, x);
        case V_PEDAL: return cds(C_PEDAL, 0, 100, x);
        case V_COOLANT: return cds(C_COOLANT, -40, 160, x);
        case V_OIL_T: return cds(C_OIL, -40, 180, x);
        case V_AMBIENT: return cds(C_AMBIENT, -50, 70, x);
        case V_BOOST: case V_BOOST_TGT:
            if (!dme(v == V_BOOST ? MV_BOOST_ACT : MV_BOOST_TGT, now, a) || !dme(MV_BARO, now, b)) return false;
            x = (a - b) / 100;   // kPa absolute - outside pressure -> bar gauge
            return true;
        case V_LOAD_REQ: return dme(MV_LOAD_REQ, now, x);
        case V_LOAD_ACT: return dme(MV_LOAD_ACT, now, x);
        case V_RAIL: return dme(MV_RAIL, now, x);
        case V_TIMING: return dme(MV_TIMING, now, x);
        case V_IAT: return dme(MV_IAT, now, x);
        case V_OIL_P: return dme(MV_OIL_P, now, x);
        case V_GEARBOX: return dme(MV_GEARBOX, now, x);
        case V_LAMBDA: return dme(MV_LAMBDA, now, x);
        case V_BARO: return dme(MV_BARO, now, x);
        case V_IAT_RISE:
            if (!dme(MV_IAT, now, a) || !cds(C_AMBIENT, -50, 70, b)) return false;
            x = a - b;
            return true;
        case V_MISFIRE:
            x = 0;
            for (unsigned c = 0; c < 4; ++c) {
                if (!dme(kMisfire[c], now, a)) return false;
                x += a;
            }
            return true;
        }
        return false;
    }

    void text(unsigned kind, unsigned tile, const char* value) {
        if (!strcmp(text_[kind][tile], value)) return;
        snprintf(text_[kind][tile], sizeof text_[kind][tile], "%s", value);
        updateModel(300u + 10u * kind + tile, bmw::BasicString<char>(value));
    }
    static void format(const Tile& t, double x, char* out, size_t size) {
        if (t.value == V_GEAR) {
            const int code = static_cast<int>(x);
            if (code == 2) snprintf(out, size, "R");   // the only code confirmed on this car (NbtAad reverse)
            else snprintf(out, size, "%d", code);
            return;
        }
        if (fabs(x) < 0.5 * pow(10.0, -t.decimals)) x = 0;   // no "-0"
        snprintf(out, size, "%.*f%s%s", t.decimals, x, *t.unit ? " " : "", t.unit);
    }

    void tick() {
        reap();
        const uint64_t now = bd_mono_ms();
        if (!cdsRegistered_ && now - initAt_ >= kCdsDelayMs) registerCds();
        if (socket_ < 0) return;
        if (visible_ && child_ <= 0 && now >= retry_) {
            const DiagnosticGateway gateway(kGatewayFile);
            char page[4];
            snprintf(page, sizeof page, "%u", page_);
            const char* args[] = {kWorker, "--host", gateway.host(), "--page", page, 0};
            child_ = launch(args, -1);
            retry_ = now + 2000;
        }
        for (unsigned i = 0; i < 8; ++i) {
            mv_frame candidate;
            struct sockaddr_in peer;
            socklen_t size = sizeof peer;
            const ssize_t length = recvfrom(socket_, &candidate, sizeof candidate, 0,
                                            reinterpret_cast<struct sockaddr*>(&peer), &size);
            if (length < 0) break;
            if (length == sizeof candidate && ntohs(peer.sin_port) == MV_WORKER_PORT && !stopping_) {
                frame_ = candidate;
                if (frame_.page != page_) sendPage();   // a worker started before the last page change
            }
        }
        for (unsigned v = 0; v < V_COUNT; ++v) {
            double x;
            if (v == V_GEAR || !value(v, now, x)) continue;
            if (!(peakHas_ & (1u << v)) || x > peak_[v]) { peak_[v] = x; peakHas_ |= 1u << v; }
        }
        if (!visible_) return;
        for (unsigned i = 0; i < kTiles; ++i) {
            const Tile& t = kPages[page_][i];
            char shown[64] = "--", sub[64] = "", peak[32];
            unsigned bar = t.hi > t.lo ? kBarFirst : kNoBar;
            double x;
            text(0, i, t.caption);
            if (value(t.value, now, x)) {
                format(t, x, shown, sizeof shown);
                if (t.hi > t.lo) {
                    const double fraction = (x - t.lo) / (t.hi - t.lo);
                    bar += fraction >= 1 ? kBarSteps : fraction > 0 ? static_cast<unsigned>(fraction * kBarSteps + 0.5) : 0u;
                }
            } else if (t.value >= V_BOOST && frame_.link == MV_LINK_NONE) strcpy(sub, "Waiting for the DME");
            if (t.value == V_GEAR) {
                if (g_cdsStamp[C_GEAR]) snprintf(sub, sizeof sub, "CDS code %d", g_cdsTenths[C_GEAR] / 10);
            } else if (t.value == V_MISFIRE) {
                int n[4];
                double m;
                bool all = true;
                for (unsigned c = 0; c < 4; ++c) { all = all && dme(kMisfire[c], now, m); n[c] = all ? static_cast<int>(m) : 0; }
                if (all) snprintf(sub, sizeof sub, "Cyl 1: %d  2: %d  3: %d  4: %d", n[0], n[1], n[2], n[3]);
            } else if (peakHas_ & (1u << t.value)) {
                format(t, peak_[t.value], peak, sizeof peak);
                double check;
                const unsigned cross = t.value == V_COOLANT ? MV_COOLANT_DME : t.value == V_OIL_T ? MV_OIL_T_DME : MV_COUNT;
                if (cross < MV_COUNT && dme(cross, now, check))   // CDS scaling not yet confirmed: show the DME beside it
                    snprintf(sub, sizeof sub, "Peak %s  DME %.0f", peak, check);
                else snprintf(sub, sizeof sub, "Peak %s", peak);
            }
            text(1, i, shown);
            text(2, i, sub);
            if (bar != bars_[i]) { updateModel(330u + i, bmw::ImageID(bar)); bars_[i] = bar; }
        }
    }

    bool visibility(const bmw::Parcel& e) {
        bool now;
        if (!e.readBool(now) || now == visible_) return true;
        visible_ = now;
        memset(&frame_, 0, sizeof frame_);
        opened_ = bd_mono_ms();
        retry_ = 0;
        if (!visible_) stopWorker();
        else tick();
        return true;
    }
    template <unsigned Page> bool showPage(const bmw::Parcel&) {
        if (page_ != Page) {
            page_ = Page;
            sendPage();
            tick();
        }
        return true;
    }
    bool resetPeaks(const bmw::Parcel&) {
        peakHas_ = 0;
        tick();
        return true;
    }

public:
    MVitals(bmw::IDispatcher& dispatcher, bmw::BasicString<char> name, unsigned major, unsigned minor,
            bmw::RHMIInterfaceVersion version, const bmw::Bundle& config, const bmw::Bundle& resources)
        : PluginApp(dispatcher, name, major, minor, version, config, resources), socket_(-1), child_(-1),
          generation_(0), page_(0), visible_(false), stopping_(false), cdsRegistered_(false), opened_(0),
          retry_(0), initAt_(0), savedPage_(0), peakHas_(0) {}

    virtual ~MVitals() { shutdown(); }
    virtual bool onFinalize() { shutdown(); return true; }
    virtual bool onInit() {
        shutdown();
        load();
        memset(text_, 0, sizeof text_);
        memset(bars_, 0, sizeof bars_);
        memset(&frame_, 0, sizeof frame_);
        initAt_ = bd_mono_ms();
        socket_ = gauge_bind(MV_PORT);
        typedef bmw::Delegate<bool, const bmw::Parcel&> Handler;
        Handler h;
        h.m_obj = this;
        h.m_exec = &Handler::execImpl<MVitals, &MVitals::visibility>;
        addHandler(100u, 11u, h);
        h.m_exec = &Handler::execImpl<MVitals, &MVitals::showPage<MV_PAGE_ENGINE> >;
        addHandler(41u, h);
        h.m_exec = &Handler::execImpl<MVitals, &MVitals::showPage<MV_PAGE_THERMAL> >;
        addHandler(42u, h);
        h.m_exec = &Handler::execImpl<MVitals, &MVitals::showPage<MV_PAGE_FUEL> >;
        addHandler(43u, h);
        h.m_exec = &Handler::execImpl<MVitals, &MVitals::resetPeaks>;
        addHandler(44u, h);
        postPoll();
        return true;
    }

    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kPollKey) return PluginApp::invokeDataUpdate(key, data);
        unsigned generation;
        if (!data.readUInt32(generation)) return false;
        if (generation == generation_) {
            savePage();   // here only: the posted poll message, not an action or CDS callback
            tick();
            postPoll();
        }
        return true;
    }
};

extern "C" {
PluginAppInfo pluginAppInfo = {1, "MVitals", "owner-development", 1, create_app<MVitals>, destroy_app};
}
