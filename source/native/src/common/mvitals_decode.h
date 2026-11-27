/* M Vitals decoders: the DME reads the worker makes and the CDS texts the plugin receives. Plain C, no state. */
#ifndef MVITALS_DECODE_H
#define MVITALS_DECODE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Payload after "62 <did>". 4AB0 / 580B absolute kPa, 480C / 5813 relative air charge %; every other DID goes to
   bd_decode_did. 1 decoded, 0 unavailable. */
int mv_decode_did(unsigned did, const unsigned char *p, size_t n, double *out);

/* A whole OBD service 06 reply ("46 <mid> ..."): the value of test tid (0x0C = misfires this driving cycle).
   CAN layout: each 9-byte record is MID TID UASID value(2) min(2) max(2), the first record's MID being the
   echo after 0x46. 1 found, 0 not. */
int mv_decode_misfire(const unsigned char *reply, size_t n, unsigned tid, double *out);

/* The number after "<key>": in a CDS text such as {"temperature":{"engine":101,"oil":93}} or
   {"temperatureExterior":12.5}. 1 found, 0 not. */
int mv_cds_number(const char *text, const char *key, double *out);

#ifdef __cplusplus
}
#endif
#endif
