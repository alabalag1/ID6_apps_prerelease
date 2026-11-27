#include "ambient_logic.h"
#include <assert.h>

using namespace ambient;

static Status status(const char* text) {
    Status s;
    assert(parseStatus(text, s));
    return s;
}

static const char kBlue[] = "{\"ambientColour\":{\"brightnessOffset\":127,\"hueAngle\":232,\"hueLayer1\":2,"
                            "\"hueLayer2\":255,\"hueLayer3\":255,\"menu\":8,\"mode\":1,\"dimOnDrive\":0}}";

static Status colour(unsigned menu, unsigned hue) {
    Status s = status(kBlue);
    s.menu = menu;
    s.hue = hue;
    return s;
}

int main() {
    // Round trip: the car-verified write is exactly the status echoed.
    char out[256];
    Status s = status(kBlue);
    buildStatus(out, sizeof out, s, 8, 232);
    assert(!strcmp(out, kBlue));
    buildStatus(out, sizeof out, s, 3, 0);
    assert(strstr(out, "\"hueAngle\":0,") && strstr(out, "\"menu\":3,"));
    Status bad;
    assert(!parseStatus("{\"ambientColour\":{\"menu\":8,\"hueAngle\":232}}", bad));   // partial
    assert(!parseStatus("{\"error\":401}", bad));
    assert(!parseStatus(0, bad));
    Status negative = status("{\"ambientColour\":{\"brightnessOffset\":-3,\"hueAngle\":0,\"hueLayer1\":2,"
                             "\"hueLayer2\":255,\"hueLayer3\":255,\"menu\":3,\"mode\":1,\"dimOnDrive\":0}}");
    assert(negative.brightnessOffset == -3);

    assert(modeCategory(4) == COMFORT && modeCategory(3) == SPORT && modeCategory(7) == ECO);
    assert(modeCategory(15) < 0 && modeCategory(63) < 0 && modeCategory(-1) < 0 && modeCategory(10) < 0);

    uint32_t wait, t = 1000;
    Logic a;
    a.settings.choice[SPORT] = 8;      // blue in Sport, Comfort leaves the driver's colour
    a.onMode(4);                       // a mode before any status: nothing can be written
    assert(a.next(t, wait) == kNone);
    assert(a.onStatus(colour(3, 0), t));       // the driver's bronze
    assert(a.settings.own == 3 && a.next(t, wait) == kNone);   // Comfort = leave as is: no write

    a.onMode(15);                      // not valid: ignored
    a.onMode(63);
    assert(a.category == COMFORT);
    a.onMode(2);                       // Sport
    assert(a.next(t, wait) == 8 && a.settings.ours == 8);
    a.onMode(2);
    assert(a.next(t, wait) == kNone);  // same mode: nothing
    // The car's two updates: new menu with the old hue, then the new hue.
    a.onStatus(colour(8, 0), t + 100);
    assert(a.settings.ours == 8 && a.settings.own == 3);
    a.onStatus(colour(8, 232), t + 200);
    assert(a.settings.hue[8] == 232);

    a.onMode(5);                       // Comfort again within 2 s: own back, after the gap
    assert(a.next(t + 500, wait) == kNone && wait == 1500);
    assert(a.next(t + 2000, wait) == 3 && a.settings.ours == kNone);
    a.onStatus(colour(3, 232), t + 2100);
    a.onStatus(colour(3, 0), t + 2200);
    assert(a.settings.hue[3] == 0 && a.settings.own == 3);

    // The driver picks white in iDrive's menu while in Sport: it becomes the own colour, Leave restores it.
    t = 10000;
    a.onMode(1);
    assert(a.next(t, wait) == 8);
    a.onStatus(colour(8, 232), t);
    a.onStatus(colour(7, 232), t + 5000);
    a.onStatus(colour(7, 120), t + 5100);
    assert(a.settings.own == 7 && a.settings.ours == kNone);
    a.onMode(4);                       // Comfort, leave as is: the driver's white stays, no write
    assert(a.next(t + 9000, wait) == kNone);

    // A slot never seen cannot be written; a learned one can.
    a.pick(5);
    assert(a.next(t + 20000, wait) == kNone && *a.note);
    a.onStatus(colour(5, 300), t + 21000);
    a.pick(8);
    assert(a.next(t + 30000, wait) == 8);
    a.pick(8);
    a.onStatus(colour(8, 232), t + 30100);
    assert(a.next(t + 40000, wait) == kNone);    // already showing

    // The first mode after start is only recorded: no write, with the status before or after it.
    {
        Logic m;
        m.settings.choice[SPORT] = 8;
        m.settings.choice[COMFORT] = 7;
        m.settings.ours = 8;                       // Sport colour left from the last drive
        m.onStatus(colour(8, 232), 0);
        m.onMode(4);                               // Comfort at start: baseline
        assert(m.category == COMFORT && m.next(100000, wait) == kNone);
        m.onMode(2);                               // a real change
        assert(m.next(100000, wait) == kNone);     // Sport colour already showing
        m.onMode(5);
        assert(m.next(103000, wait) == 7);
        Logic n;
        n.settings.choice[SPORT] = 8;
        n.onMode(2);                               // baseline before any status
        n.onStatus(colour(3, 0), 0);
        assert(n.next(100000, wait) == kNone);
        Logic p;
        p.settings.choice[SPORT] = 8;
        p.onMode(4);
        p.onMode(2);                               // a real change before any status waits for it
        assert(p.next(100000, wait) == kNone);
        p.onStatus(colour(3, 0), 100);
        assert(p.next(100000, wait) == 8);
    }

    // Sport, Eco within the gap, then Comfort (leave as is) before the gap opens: the driver's own comes back,
    // never the pending Eco colour.
    {
        Logic m;
        m.settings.choice[SPORT] = 8;
        m.settings.choice[ECO] = 7;
        m.onStatus(colour(3, 0), 0);
        m.onMode(4);
        m.onMode(2);
        assert(m.next(100000, wait) == 8);
        m.onStatus(colour(8, 232), 100200);
        m.onMode(8);
        assert(m.next(101000, wait) == kNone && wait == 1000);
        m.onMode(5);
        assert(m.next(102000, wait) == 3 && m.settings.ours == kNone);
        m.onMode(11);                   // not mapped: shown, nothing written
        assert(m.rawMode == 11 && m.category == COMFORT);
    }

    // Follow off: driving modes write nothing.
    a.setFollow(false);
    a.onMode(2);
    a.onMode(5);
    assert(a.next(t + 50000, wait) == kNone);

    // Settings round trip and invalid hues filtered.
    unsigned char d[Settings::BYTES];
    a.settings.store(d);
    Settings b;
    assert(b.load(d, sizeof d) && !b.follow && b.choice[SPORT] == 8 && b.hue[5] == 300 && b.hue[3] == 0);
    d[0] = 'X';
    assert(!b.load(d, sizeof d));
    Logic c;
    c.onStatus(colour(15, 232), 0);           // 0xf = not filled
    assert(!c.haveStatus);
    c.onStatus(colour(6, kInvalidHue), 0);
    assert(c.haveStatus && c.settings.hue[6] == kNoHue);
    return 0;
}
