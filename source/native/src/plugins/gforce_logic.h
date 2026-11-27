#ifndef GFORCE_LOGIC_H
#define GFORCE_LOGIC_H

// G-Force: pure logic, host-tested (tests/test_gforce.cpp). All accelerations are integer centi-g (cg).
// The CDS text is '{"acceleration":{"lateral":%1.2f,"longitudinal":%1.2f}}' (libhmiremoting), so a hand parser
// avoids strtod and the HMI's locale. Display convention after zero and swap: lateral > 0 = left,
// longitudinal > 0 = accelerating. Which raw sign means which is not car-verified yet; the swaps cover it.

#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const int kGfLimit = 300;          // |a| above 3 g is a bad sample (65535 = invalid after start)
static const int kGfThreshold = 50;       // "time above 0.5 g"
static const uint32_t kGfMaxStepMs = 200; // a gap in the data does not count as time above the threshold

// Number after "<key>": in centi-units (rounded down to 2 decimals). False if missing or malformed.
inline bool gfParseCenti(const char* text, const char* key, int& out) {
    if (!text || !key) return false;
    char pattern[40];
    size_t length = strlen(key);
    if (length + 3 > sizeof pattern) return false;
    pattern[0] = '"';
    memcpy(pattern + 1, key, length);
    pattern[length + 1] = '"';
    pattern[length + 2] = 0;
    const char* p = strstr(text, pattern);
    if (!p) return false;
    p += length + 2;
    while (*p == ' ' || *p == ':') ++p;
    bool negative = *p == '-';
    if (negative) ++p;
    if (*p < '0' || *p > '9') return false;
    long whole = 0;
    for (unsigned digits = 0; *p >= '0' && *p <= '9'; ++p)
        if (++digits <= 6) whole = whole * 10 + (*p - '0');
    int fraction = 0;
    if (*p == '.') {
        ++p;
        if (*p >= '0' && *p <= '9') fraction = 10 * (*p++ - '0');
        if (*p >= '0' && *p <= '9') fraction += *p - '0';
    }
    long value = whole * 100 + fraction;
    out = static_cast<int>(negative ? -value : value);
    return true;
}

// Both axes present and plausible.
inline bool gfParseAcceleration(const char* text, int& lateral, int& longitudinal) {
    int lat, lon;
    if (!gfParseCenti(text, "lateral", lat) || !gfParseCenti(text, "longitudinal", lon)) return false;
    if (lat < -kGfLimit || lat > kGfLimit || lon < -kGfLimit || lon > kGfLimit) return false;
    lateral = lat;
    longitudinal = lon;
    return true;
}

inline int gfMagnitude(int lateral, int longitudinal) {
    return static_cast<int>(sqrt(static_cast<double>(lateral) * lateral + static_cast<double>(longitudinal) * longitudinal) + 0.5);
}

struct GfSettings {
    bool swap_lateral, swap_longitudinal;
    int zero_lateral, zero_longitudinal;   // raw cg subtracted before the swap
};

struct GfPeaks { int accel, brake, left, right, combined; };   // cg, >= 0

// Per-direction maxima; true when any grew.
inline bool gfMergePeaks(GfPeaks& into, const GfPeaks& from) {
    const int* f = &from.accel;
    int* t = &into.accel;
    bool grew = false;
    for (unsigned i = 0; i < 5; ++i)
        if (f[i] > t[i]) { t[i] = f[i]; grew = true; }
    return grew;
}

struct GfSession {
    GfPeaks peak;
    uint32_t above_ms;
    uint64_t last_ms;          // previous tracked sample, 0 = none
};

inline void gfCorrect(const GfSettings& s, int raw_lat, int raw_lon, int& lat, int& lon) {
    lat = raw_lat - s.zero_lateral;
    lon = raw_lon - s.zero_longitudinal;
    if (s.swap_lateral) lat = -lat;
    if (s.swap_longitudinal) lon = -lon;
}

// Peaks and records count only once the car has reported a speed above 0 (km/h, -1 = none reported yet):
// parked offsets and door slams never make a peak.
inline bool gfTracking(int speed) { return speed > 0; }

// Small non-blocking save: write <path>.tmp, then rename over <path>. No fsync (the HMI looper must not wait on
// flash); a power cut can lose the last save, never leave a half-written file.
inline bool gfSaveBytes(const char* path, const unsigned char* data, size_t length) {
    char temporary[128];
    int size = snprintf(temporary, sizeof temporary, "%s.tmp", path);
    if (size < 0 || static_cast<unsigned>(size) >= sizeof temporary) return false;
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    bool saved = write(fd, data, length) == static_cast<ssize_t>(length);
    if (close(fd) != 0) saved = false;
    if (saved && rename(temporary, path) == 0) return true;
    unlink(temporary);
    return false;
}

// One corrected sample into the session (only while tracking, i.e. not known to be parked).
inline void gfTrack(GfSession& session, int lat, int lon, uint64_t now_ms) {
    GfPeaks sample = {lon > 0 ? lon : 0, lon < 0 ? -lon : 0, lat > 0 ? lat : 0, lat < 0 ? -lat : 0,
                      gfMagnitude(lat, lon)};
    gfMergePeaks(session.peak, sample);
    if (session.last_ms && now_ms > session.last_ms && now_ms - session.last_ms <= kGfMaxStepMs &&
        sample.combined > kGfThreshold)
        session.above_ms += static_cast<uint32_t>(now_ms - session.last_ms);
    session.last_ms = now_ms;
}

// Persistence: 'G','F',version, then little-endian 16-bit fields.
enum { kGfRecordBytes = 3 + 2 * 5, kGfSettingsBytes = 3 + 1 + 2 * 2 };

inline void gfPut16(unsigned char* p, int v) {
    p[0] = static_cast<unsigned char>(v & 0xff);
    p[1] = static_cast<unsigned char>((v >> 8) & 0xff);
}
inline int gfGet16(const unsigned char* p) {
    return static_cast<int16_t>(static_cast<uint16_t>(p[0] | (p[1] << 8)));
}

inline void gfEncodeRecords(const GfPeaks& r, unsigned char* out) {
    out[0] = 'G'; out[1] = 'F'; out[2] = 1;
    const int* v = &r.accel;
    for (unsigned i = 0; i < 5; ++i) gfPut16(out + 3 + 2 * i, v[i]);
}
inline bool gfDecodeRecords(const unsigned char* in, size_t length, GfPeaks& r) {
    if (length != kGfRecordBytes || in[0] != 'G' || in[1] != 'F' || in[2] != 1) return false;
    GfPeaks read;
    int* v = &read.accel;
    for (unsigned i = 0; i < 5; ++i) {
        v[i] = gfGet16(in + 3 + 2 * i);
        if (v[i] < 0 || v[i] > kGfLimit) return false;
    }
    r = read;
    return true;
}

inline void gfEncodeSettings(const GfSettings& s, unsigned char* out) {
    out[0] = 'G'; out[1] = 'F'; out[2] = 's';
    out[3] = static_cast<unsigned char>((s.swap_lateral ? 1 : 0) | (s.swap_longitudinal ? 2 : 0));
    gfPut16(out + 4, s.zero_lateral);
    gfPut16(out + 6, s.zero_longitudinal);
}
inline bool gfDecodeSettings(const unsigned char* in, size_t length, GfSettings& s) {
    if (length != kGfSettingsBytes || in[0] != 'G' || in[1] != 'F' || in[2] != 's' || in[3] > 3) return false;
    GfSettings read = {(in[3] & 1) != 0, (in[3] & 2) != 0, gfGet16(in + 4), gfGet16(in + 6)};
    if (read.zero_lateral < -kGfLimit || read.zero_lateral > kGfLimit ||
        read.zero_longitudinal < -kGfLimit || read.zero_longitudinal > kGfLimit) return false;
    s = read;
    return true;
}

// Friction circle: a 12 x 12 grid of 32 px cells (384 px), each showing nothing or one dot at one of 3 x 3
// sub-positions. kGfScale cg is the outer ring; points beyond it are pulled onto the ring.
static const int kGfCells = 12, kGfSub = 3, kGfScale = 120;
static const int kGfSteps = kGfCells * kGfSub;   // 36 positions per axis

// value * by / over (over > 0), truncated. Unsigned division on purpose: a signed variable divisor makes g++ 4.4.2
// call __aeabi_idiv, which no plugin running on the car imports yet (__aeabi_uidiv is proven by LaunchDeck).
inline int gfScale(int value, int by, int over) {
    unsigned magnitude = static_cast<unsigned>(value < 0 ? -value : value) * static_cast<unsigned>(by) /
                         static_cast<unsigned>(over);
    return value < 0 ? -static_cast<int>(magnitude) : static_cast<int>(magnitude);
}

// Sub-position (0..35) per axis of a corrected sample; left and accelerating are up/left on screen.
inline void gfGridPosition(int lat, int lon, int& column, int& row) {
    const int edge = kGfScale * 31 / 32;   // keep the dot inside the outer ring
    int magnitude = gfMagnitude(lat, lon);
    if (magnitude > edge) {
        lat = gfScale(lat, edge, magnitude);
        lon = gfScale(lon, edge, magnitude);
    }
    // position = (scale - value) / (2 scale) * steps, floored
    column = (kGfScale - lat) * kGfSteps / (2 * kGfScale);
    row = (kGfScale - lon) * kGfSteps / (2 * kGfScale);
    if (column < 0) column = 0;
    if (column >= kGfSteps) column = kGfSteps - 1;
    if (row < 0) row = 0;
    if (row >= kGfSteps) row = kGfSteps - 1;
}

// Per cell: 0 = empty, else 1 + level * 9 + sub-position (level 0 = live dot, 1..3 = fading trail).
// Newer points win a shared cell. points[0] is the newest.
static const int kGfLevels = 4;
inline void gfCells(const int* columns, const int* rows, unsigned count, unsigned char* cells) {
    memset(cells, 0, kGfCells * kGfCells);
    for (unsigned i = count; i-- > 0;) {
        int level = i == 0 ? 0 : 1 + static_cast<int>((i - 1) * (kGfLevels - 1) / (count > 1 ? count - 1 : 1));
        if (level >= kGfLevels) level = kGfLevels - 1;
        int cell_column = columns[i] / kGfSub, cell_row = rows[i] / kGfSub;
        int sub = (rows[i] - cell_row * kGfSub) * kGfSub + (columns[i] - cell_column * kGfSub);
        cells[cell_row * kGfCells + cell_column] = static_cast<unsigned char>(1 + level * 9 + sub);
    }
}

#endif
