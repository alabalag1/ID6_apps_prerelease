/* M Vitals diagnostics worker: reads what CDS does not publish from the DME (and the EGS on HSFZ), one request at a
 * time over the shared diag_link (HSFZ with the shared lease, MOST tunnel fallback), and sends mv_frame to the plugin.
 * Values of the page on screen are read fast, the rest slowly so their peaks keep moving. Read only. */
#define _POSIX_C_SOURCE 200809L
#include "diag_link.h"
#include "gauge_coexistence.h"
#include "gauge_core.h"
#include "mvitals_decode.h"
#include "mvitals_frame.h"
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#define E (1u << MV_PAGE_ENGINE)
#define T (1u << MV_PAGE_THERMAL)
#define F (1u << MV_PAGE_FUEL)

/* service 22: DID a b; 01: PID a; 06: MID a. fast_ms while one of pages is on screen, slow_ms otherwise. */
static const struct { unsigned char service, a, b; unsigned pages, fast_ms, slow_ms; } reads[MV_COUNT] = {
    [MV_BARO]       = {0x22, 0x42, 0x01, E|F, 2000, 5000},
    [MV_BOOST_ACT]  = {0x22, 0x58, 0x0b, E|F,  250, 2000},
    [MV_BOOST_TGT]  = {0x22, 0x4a, 0xb0, F,    250, 2000},
    [MV_LOAD_REQ]   = {0x22, 0x48, 0x0c, F,    250, 2000},
    [MV_LOAD_ACT]   = {0x22, 0x58, 0x13, E|F,  250, 2000},
    [MV_RAIL]       = {0x22, 0x56, 0xd7, F,    250, 2000},
    [MV_TIMING]     = {0x01, 0x0e, 0,    F,    250, 2000},
    [MV_IAT]        = {0x22, 0x58, 0x0f, T,   1000, 4000},
    [MV_OIL_P]      = {0x22, 0x58, 0x6f, E|T,  500, 4000},
    [MV_GEARBOX]    = {0x22, 0xda, 0x12, T,   2000, 8000},
    [MV_LAMBDA]     = {0x22, 0x58, 0x89, F,    500, 4000},
    [MV_COOLANT_DME]= {0x01, 0x05, 0,    T,   5000, 10000},
    [MV_OIL_T_DME]  = {0x01, 0x5c, 0,    T,   5000, 10000},
    [MV_MIS1]       = {0x06, 0xa2, 0,    F,   2000, 10000},
    [MV_MIS2]       = {0x06, 0xa3, 0,    F,   2000, 10000},
    [MV_MIS3]       = {0x06, 0xa4, 0,    F,   2000, 10000},
    [MV_MIS4]       = {0x06, 0xa5, 0,    F,   2000, 10000},
};

/* 1 decoded, 0 refused or unavailable, -1 link lost, -3 this read failed but the link is kept (MOST). */
static int read_value(struct diag_link *link, unsigned i, double *out) {
    unsigned char request[3] = {reads[i].service, reads[i].a, reads[i].b};
    unsigned char prefix[3] = {(unsigned char)(reads[i].service + 0x40), reads[i].a, reads[i].b};
    unsigned char reply[64];   /* 06 replies are 19 bytes; HSFZ treats a reply over the buffer as a lost link */
    unsigned negative, ecu = 0x12, n = reads[i].service == 0x22 ? 3 : 2;
    int got;
    /* On MOST only the DME answers: gearbox temperature from DME 4650 instead of EGS DA12. */
    if (i == MV_GEARBOX) {
        if (diag_link_on_most(link)) { request[1] = prefix[1] = 0x46; request[2] = prefix[2] = 0x50; }
        else ecu = 0x18;
    }
    got = diag_link_request(link, ecu, request, n, prefix, n, reply, sizeof reply, 500, &negative);
    if (got == -2) return 0;
    if (got < 0) return got == -3 ? -3 : -1;
    if (reads[i].service == 0x06) return mv_decode_misfire(reply, (size_t)got, 0x0c, out);
    if ((unsigned)got <= n) return 0;
    if (reads[i].service == 0x01) return bd_decode_obd(request[1], reply + n, (size_t)got - n, out);
    return mv_decode_did(((unsigned)request[1] << 8) | request[2], reply + n, (size_t)got - n, out);
}

int main(int argc, char **argv) {
    struct diag_link_cfg cfg = {0, 6801, DIAG_AUTO, DIAG_LOOP, "mvitals", 1};
    struct diag_link link;
    struct mv_frame frame;
    uint64_t due[MV_COUNT], last_sent = 0;
    unsigned cycles = 0, count = 0, page = MV_PAGE_ENGINE, i;
    for (int a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "--host") && a + 1 < argc && !cfg.host) cfg.host = argv[++a];
        else if ((!strcmp(argv[a], "--port") || !strcmp(argv[a], "--cycles") || !strcmp(argv[a], "--page")) &&
                 a + 1 < argc) {
            const char *name = argv[a];
            char *end;
            unsigned long value = strtoul(argv[++a], &end, 10);
            if (*end || value > 65535) return 2;
            if (!strcmp(name, "--port") && value) cfg.port = (unsigned)value;
            else if (!strcmp(name, "--cycles") && value) cycles = (unsigned)value;
            else if (!strcmp(name, "--page") && value < MV_PAGES) page = (unsigned)value;
            else return 2;
        } else return 2;
    }
    const pid_t parent = getppid();
    const int socket_fd = gauge_bind(MV_WORKER_PORT);   /* also keeps a second worker out */
    if (socket_fd < 0 || parent <= 1) return 1;
    const struct sockaddr_in peer = gauge_local_address(MV_PORT);
    memset(&frame, 0, sizeof frame);
    frame.page = page;
    {
        const uint64_t now = bd_mono_ms();
        for (i = 0; i < MV_COUNT; ++i) due[i] = now + (reads[i].pages & (1u << page) ? 0 : 300 + 50 * i);
    }
    diag_link_signals();
    diag_link_init(&link, &cfg);
    while (diag_running && getppid() == parent && (!cycles || count < cycles)) {
        unsigned char command;
        uint64_t now = bd_mono_ms();
        unsigned next = MV_COUNT;
        while (recv(socket_fd, &command, 1, 0) == 1)
            if (command < MV_PAGES && command != page) {
                page = command;
                frame.page = page;
                for (i = 0; i < MV_COUNT; ++i)
                    if ((reads[i].pages & (1u << page)) && due[i] > now) due[i] = now;
            }
        for (i = 0; i < MV_COUNT; ++i)
            if (due[i] <= now && (next == MV_COUNT || due[i] < due[next])) next = i;
        if (next < MV_COUNT && diag_link_up(&link)) {
            double value = 0;
            const unsigned period = reads[next].pages & (1u << page) ? reads[next].fast_ms : reads[next].slow_ms;
            int rc;
            diag_link_tick(&link);
            rc = read_value(&link, next, &value);
            now = bd_mono_ms();
            if (rc == 1) {
                frame.value[next] = value;
                frame.sample[next] = now;
                due[next] = now + period;
            } else if (rc == 0) {          /* refused or implausible: ask again much later */
                frame.sample[next] = 0;
                due[next] = now + (period > 10000 ? period : 10000);
            } else if (rc == -3) {         /* a tunnel request waits 2 s; an unanswered 06 should not stall the page */
                due[next] = now + (reads[next].service == 0x06 ? 30000 : 5000);
            } else {
                diag_link_drop(&link);
                if (diag_link_lost(&link)) diag_running = 0;
            }
            frame.link = rc == -1 ? MV_LINK_NONE : diag_link_on_most(&link) ? MV_LINK_MOST : MV_LINK_HSFZ;
            (void)sendto(socket_fd, &frame, sizeof frame, 0, (const struct sockaddr *)&peer, sizeof peer);
            last_sent = now;
            ++count;
            (void)diag_link_should_yield(&link, bd_mono_ms());
        } else {
            struct pollfd wait = {socket_fd, POLLIN, 0};
            uint64_t soonest = now + 1000;
            for (i = 0; i < MV_COUNT; ++i) if (due[i] < soonest) soonest = due[i];
            /* Nothing to read soon: give the gateway lease back instead of sitting on it. */
            if (link.fd >= 0 && !diag_link_on_most(&link) && soonest > now + 100) diag_link_drop(&link);
            if (now - last_sent >= 1000) {   /* keep the plugin's link state current while nothing is read */
                if (next < MV_COUNT) frame.link = MV_LINK_NONE;
                (void)sendto(socket_fd, &frame, sizeof frame, 0, (const struct sockaddr *)&peer, sizeof peer);
                last_sent = now;
            }
            (void)poll(&wait, 1, soonest <= now ? 20 : soonest - now > 50 ? 50 : (int)(soonest - now));
        }
    }
    diag_link_close(&link);
    close(socket_fd);
    return 0;
}
