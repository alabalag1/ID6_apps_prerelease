/* M Vitals decoders against the replies a G30 (B48, DME 0F2426, EGS 0F21D0) gave at idle on 2026-11-27
   (airplay-mirror/hu/apps-20261127-2037/dme.jsonl, dme-misfire.jsonl, egs.jsonl), and the CDS text formats. */
#include "gauge_core.h"
#include "mvitals_decode.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static size_t hex(const char *s, unsigned char *out) {
    size_t n = 0;
    unsigned b;
    while (*s && sscanf(s, "%2x", &b) == 1) { out[n++] = (unsigned char)b; s += 2; }
    return n;
}
static void did(unsigned id, const char *payload, double expected) {
    unsigned char p[8];
    double x = -999;
    size_t n = hex(payload, p);
    assert(mv_decode_did(id, p, n, &x));
    if (fabs(x - expected) > 0.01) { fprintf(stderr, "DID %04X: %f, expected %f\n", id, x, expected); assert(0); }
}
static void obd(unsigned pid, const char *payload, double expected) {
    unsigned char p[8];
    double x = -999;
    size_t n = hex(payload, p);
    assert(bd_decode_obd(pid, p, n, &x));
    if (fabs(x - expected) > 0.01) { fprintf(stderr, "PID %02X: %f, expected %f\n", pid, x, expected); assert(0); }
}
static int misfire(const char *reply, unsigned tid, double *x) {
    unsigned char p[32];
    return mv_decode_misfire(p, hex(reply, p), tid, x);
}
static double cds(const char *text, const char *key) {
    double x = -999;
    assert(mv_cds_number(text, key, &x));
    return x;
}

int main(void) {
    double x;
    unsigned char p[4];
    /* BMW DIDs; boost target/actual against baro and MAP read in the same minute */
    did(0x4ab0, "5e73", 94.45);   /* boost setpoint, abs kPa: baro 4201 = 94.46, so 0 bar target at idle */
    did(0x580b, "5780", 87.5);    /* boost actual, abs kPa: OBD 0B MAP = 87 */
    did(0x480c, "030f", 18.35);   /* requested air charge % */
    did(0x5813, "18", 18.0);      /* actual air charge %, next to the request */
    did(0x4201, "5e76", 94.46);   /* ambient pressure kPa: OBD 33 = 94 */
    did(0x56d7, "1381", 99.86);   /* rail bar: OBD 23 = 98.5 */
    did(0x586f, "09fe", 2.558);   /* oil pressure bar */
    did(0x580f, "67", 29.25);     /* intake air C: OBD 0F = 30 */
    did(0x5889, "1012", 1.0044);  /* lambda */
    did(0xda12, "0065", 53);      /* EGS gearbox oil C: EGS 6000 0x5D - 40 = 53 */
    did(0x4650, "96", 64.5);      /* DME's gearbox oil C (MOST stand-in) */
    assert(!mv_decode_did(0x4a49, p, hex("ffff", p), &x));   /* timing DID unusable on this car */
    assert(!mv_decode_did(0x5813, p, hex("0018", p), &x));   /* wrong length */
    assert(!mv_decode_did(0x4ab0, p, hex("0100", p), &x));   /* 1 kPa absolute is not a pressure here */
    /* OBD service 01 */
    obd(0x0c, "0b3a", 718.5); obd(0x0d, "00", 0); obd(0x05, "8d", 101); obd(0x5c, "85", 93);
    obd(0x0f, "46", 30); obd(0x23, "03d9", 98.5); obd(0x0b, "57", 87); obd(0x33, "5e", 94);
    obd(0x0e, "7e", -1);
    /* OBD service 06, MIDs A2..A5 = cylinders 1..4: TID 0B average of 10 cycles, 0C this cycle */
    assert(misfire("46a20b2400020000ffffa20c2400000000ffff", 0x0c, &x) && x == 0);
    assert(misfire("46a20b2400020000ffffa20c2400000000ffff", 0x0b, &x) && x == 2);
    assert(misfire("46a30b2400040000ffffa30c2400000000ffff", 0x0c, &x) && x == 0);
    assert(misfire("46a40b2400050000ffffa40c2400010000ffff", 0x0c, &x) && x == 1);
    assert(misfire("46a40b2400050000ffffa40c2400010000ffff", 0x0b, &x) && x == 5);
    assert(misfire("46a50b2400020000ffffa50c2400000000ffff", 0x0c, &x) && x == 0);
    assert(!misfire("46a20b2400020000ffffa20c24000000", 0x0c, &x));   /* cut short */
    assert(!misfire("46a00b2400020000ffff", 0x0c, &x));
    assert(!misfire("7f0612", 0x0c, &x));
    /* CDS texts, formats from libhmiremoting.so */
    assert(cds("{\"RPMSpeed\":780}", "RPMSpeed") == 780);
    assert(cds("{\"torque\":-12}", "torque") == -12);
    assert(cds("{\"speedActual\":0}", "speedActual") == 0);
    assert(cds("{\"gear\":2}", "gear") == 2);
    assert(cds("{\"temperature\":{\"engine\":101,\"oil\":93}}", "engine") == 101);
    assert(cds("{\"temperature\":{\"engine\":101,\"oil\":93}}", "oil") == 93);
    assert(fabs(cds("{\"temperatureExterior\":12.5}", "temperatureExterior") - 12.5) < 1e-9);
    assert(cds("{\"acceleratorPedal\":{\"position\":15,\"ecoPosition\":40}}", "position") == 15);
    assert(cds("{\"acceleratorPedal\":{\"ecoPosition\":40,\"position\":15}}", "position") == 15);
    assert(!mv_cds_number("{\"temperature\":{\"engine\":101}}", "oil", &x));
    assert(!mv_cds_number("{\"gear\":\"x\"}", "gear", &x));
    assert(!mv_cds_number("{\"gear\":", "gear", &x));
    assert(!mv_cds_number(0, "gear", &x));
    puts("test-mvitals: ok");
    return 0;
}
