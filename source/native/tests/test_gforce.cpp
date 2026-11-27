#include "gforce_logic.h"
#include <assert.h>
#include <stdlib.h>

int main() {
    int lat = 0, lon = 0;
    assert(gfParseAcceleration("{\"acceleration\":{\"lateral\":-0.12,\"longitudinal\":0.25}}", lat, lon));
    assert(lat == -12 && lon == 25);
    assert(gfParseAcceleration("{\"acceleration\":{\"lateral\":1.5,\"longitudinal\":-0.07}}", lat, lon));
    assert(lat == 150 && lon == -7);
    // 65535 = invalid, anything beyond 3 g, missing keys: rejected and the last values kept
    assert(!gfParseAcceleration("{\"acceleration\":{\"lateral\":0.10,\"longitudinal\":65535.00}}", lat, lon));
    assert(!gfParseAcceleration("{\"acceleration\":{\"lateral\":-3.01,\"longitudinal\":0.00}}", lat, lon));
    assert(!gfParseAcceleration("{\"acceleration\":{\"lateral\":0.10}}", lat, lon));
    assert(!gfParseAcceleration("{\"acceleration\":{\"lateral\":-,\"longitudinal\":0.00}}", lat, lon));
    assert(lat == 150 && lon == -7);
    int speed = -1;
    assert(gfParseCenti("{\"speedActual\":57}", "speedActual", speed) && speed == 5700);

    // speed gate: unknown (-1) and stopped do not count
    assert(!gfTracking(-1) && !gfTracking(0) && gfTracking(1));

    // zero then swap
    GfSettings settings = {false, true, -10, -20};
    gfCorrect(settings, -10, 30, lat, lon);
    assert(lat == 0 && lon == -50);

    // peaks per direction, time above 0.5 g with gaps not counted
    GfSession session;
    memset(&session, 0, sizeof session);
    gfTrack(session, 40, -60, 1000);   // first sample: no time yet
    gfTrack(session, -30, 80, 1100);   // 0.85 g for 100 ms
    gfTrack(session, 0, 10, 1200);     // below
    gfTrack(session, 0, 90, 1300);     // above, 100 ms
    gfTrack(session, 0, 90, 2000);     // above but after a 700 ms gap: not counted
    assert(session.peak.accel == 90 && session.peak.brake == 60);
    assert(session.peak.left == 40 && session.peak.right == 30 && session.peak.combined == 90);
    assert(session.above_ms == 200);

    GfPeaks records = {50, 70, 10, 0, 80};
    assert(gfMergePeaks(records, session.peak));
    assert(records.accel == 90 && records.brake == 70 && records.left == 40 && records.right == 30 && records.combined == 90);
    assert(!gfMergePeaks(records, session.peak));

    unsigned char bytes[kGfRecordBytes];
    gfEncodeRecords(records, bytes);
    GfPeaks back = {0, 0, 0, 0, 0};
    assert(gfDecodeRecords(bytes, sizeof bytes, back) && back.brake == 70 && back.combined == 90);
    assert(!gfDecodeRecords(bytes, sizeof bytes - 1, back));
    bytes[3] = 0xff; bytes[4] = 0x7f;   // implausible
    assert(!gfDecodeRecords(bytes, sizeof bytes, back));

    unsigned char saved[kGfSettingsBytes];
    gfEncodeSettings(settings, saved);
    char path[] = "/tmp/test-gforce-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    assert(gfSaveBytes(path, saved, sizeof saved));
    FILE* file = fopen(path, "rb");
    unsigned char reread[16];
    assert(file && fread(reread, 1, sizeof reread, file) == sizeof saved);
    fclose(file);
    assert(!memcmp(reread, saved, sizeof saved));
    char temporary[64];
    snprintf(temporary, sizeof temporary, "%s.tmp", path);
    assert(access(temporary, F_OK) != 0);   // renamed away
    unlink(path);
    GfSettings loaded = {true, false, 0, 0};
    assert(gfDecodeSettings(saved, sizeof saved, loaded));
    assert(!loaded.swap_lateral && loaded.swap_longitudinal && loaded.zero_lateral == -10 && loaded.zero_longitudinal == -20);

    // grid: centre, left edge (left = positive lateral = screen left), accel = up, clamp onto the ring
    int column, row;
    gfGridPosition(0, 0, column, row);
    assert(column == 18 && row == 18);
    gfGridPosition(500, 0, column, row);
    assert(column == 0 && row == 18);
    gfGridPosition(-500, 0, column, row);
    assert(column == 35 && row == 18);
    gfGridPosition(0, 60, column, row);
    assert(column == 18 && row == 9);
    gfGridPosition(-500, -500, column, row);   // right + braking, pulled onto the ring
    assert(column == 30 && row == 30);

    unsigned char cells[kGfCells * kGfCells];
    const int columns[] = {18, 18, 0}, rows[] = {9, 10, 18};
    gfCells(columns, rows, 3, cells);
    assert(cells[3 * kGfCells + 6] == 1 + 0 * 9 + 0 * 3 + 0);   // live dot wins the shared cell
    assert(cells[6 * kGfCells + 0] == 1 + 2 * 9 + 0 * 3 + 0);   // older point, fainter level
    unsigned used = 0;
    for (unsigned i = 0; i < sizeof cells; ++i) used += cells[i] != 0;
    assert(used == 2);
    return 0;
}
