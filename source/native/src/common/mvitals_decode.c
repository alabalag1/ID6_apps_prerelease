#include "mvitals_decode.h"
#include "gauge_core.h"
#include <stdlib.h>
#include <string.h>

/* Scalings from the iDrive 7 M Vitals config (car_vitals app.json, config.dme). G30 B48 at idle, 2026-11-27:
   4AB0 5E73 -> 94.45 kPa (baro 4201 94.46), 580B 5780 -> 87.5 kPa (MAP 01 0B 87), 480C 030F -> 18.4 %,
   5813 18 -> 18.0 %. */
int mv_decode_did(unsigned did, const unsigned char *p, size_t n, double *out) {
    double x;
    if (!p || !out) return 0;
    switch (did) {
    case 0x4ab0: case 0x580b:
        if (n != 2) return 0;
        x = (((unsigned)p[0] << 8) | p[1]) / 256.0;
        if (x < 20 || x > 400) return 0;
        break;
    case 0x480c:
        if (n != 2) return 0;
        x = (((unsigned)p[0] << 8) | p[1]) * 0.0234375;
        if (x > 250) return 0;
        break;
    case 0x5813:
        if (n != 1) return 0;
        x = p[0] * 0.75;
        break;
    default:
        return bd_decode_did(did, p, n, out);
    }
    *out = x;
    return 1;
}

int mv_decode_misfire(const unsigned char *reply, size_t n, unsigned tid, double *out) {
    size_t i;
    if (!reply || !out || n < 10 || reply[0] != 0x46) return 0;
    for (i = 1; i + 9 <= n; i += 9) {
        if (reply[i] != reply[1] || reply[i+1] != tid) continue;
        *out = ((unsigned)reply[i+3] << 8) | reply[i+4];
        return 1;
    }
    return 0;
}

int mv_cds_number(const char *text, const char *key, double *out) {
    const char *p;
    char *end;
    size_t k;
    double x;
    if (!text || !key || !out || !*key) return 0;
    k = strlen(key);
    for (p = strchr(text, '"'); p; p = strchr(p + 1, '"')) {
        if (strncmp(p + 1, key, k) || p[k + 1] != '"') continue;
        p += k + 2;
        while (*p == ' ' || *p == ':') ++p;
        if (!(*p == '-' || (*p >= '0' && *p <= '9'))) return 0;
        x = strtod(p, &end);
        if (end == p) return 0;
        *out = x;
        return 1;
    }
    return 0;
}
