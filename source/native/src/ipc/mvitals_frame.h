#ifndef MVITALS_FRAME_H
#define MVITALS_FRAME_H

#include <stdint.h>

/* Loopback UDP: the worker binds MV_WORKER_PORT (one worker at a time) and sends frames to the plugin on MV_PORT;
   the plugin sends the page on screen (one byte, MV_PAGE_*) to MV_WORKER_PORT. */
enum { MV_PORT = 42620, MV_WORKER_PORT = 42621 };
enum { MV_PAGE_ENGINE, MV_PAGE_THERMAL, MV_PAGE_FUEL, MV_PAGES };
enum { MV_LINK_NONE, MV_LINK_HSFZ, MV_LINK_MOST };

/* DME / EGS values. Pressures absolute kPa (the plugin subtracts MV_BARO), temperatures C, rail bar,
   oil pressure bar, load %, timing degrees, misfires counts this driving cycle. */
enum { MV_BARO, MV_BOOST_ACT, MV_BOOST_TGT, MV_LOAD_REQ, MV_LOAD_ACT, MV_RAIL, MV_TIMING, MV_IAT, MV_OIL_P,
       MV_GEARBOX, MV_LAMBDA, MV_COOLANT_DME, MV_OIL_T_DME, MV_MIS1, MV_MIS2, MV_MIS3, MV_MIS4, MV_COUNT };

struct mv_frame {
    uint64_t sample[MV_COUNT];   /* worker CLOCK_MONOTONIC ms of each value, 0 = none */
    double value[MV_COUNT];
    uint32_t link;               /* MV_LINK_* */
    uint32_t page;
};

#endif
