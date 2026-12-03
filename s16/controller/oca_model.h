#ifndef S16_OCA_MODEL_H
#define S16_OCA_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "controller.h"

/* AES70 subset, not a conforming full device. EV1 subscriptions are scoped
 * to a fixed UDP peer by the OCP.1 layer; session locking is absent. */
enum {
    S16_OCA_DEVICE_MANAGER = 1,
    S16_OCA_SUBSCRIPTION_MANAGER = 4,
    S16_OCA_ROOT = 100,
    S16_OCA_GAIN = 1000,              /* base + input number - 1 */
    S16_OCA_PHANTOM = 1016,
    S16_OCA_GAIN_APPLIED = 1032,      /* policy SRAM, not hardware readback */
    S16_OCA_PHANTOM_APPLIED = 1048,
    S16_OCA_MONITOR_SOURCE = 1064,    /* 0 local inputs, 1 AES67 RX slots */
    S16_OCA_MONITOR_CHANNEL,
    S16_OCA_RX_GROUP, S16_OCA_RX_PORT,
    S16_OCA_TX_A_GROUP, S16_OCA_TX_A_PORT,
    S16_OCA_TX_B_GROUP, S16_OCA_TX_B_PORT,
    S16_OCA_MONITOR_STEREO,
    S16_OCA_CLASS_VERSION = 1
};

enum { S16_OCA_STREAM_COUNT = 3 };

/* Desired selection for this AES67 profile, not the legacy panel algorithm.
 * Mono selects first (1..16 local, 1..8 return); second is zero. Stereo
 * selects first and first+1. Source and stereo changes clamp first to fit;
 * explicit channel sets outside its current range are rejected. */
struct s16_oca_monitor { uint8_t source, first, second; };
struct s16_oca_monitor s16_oca_desired_monitor(void);

/* Defined in the model for image diagnostics; layout in controller.h. */
extern struct s16_preamp s16_preamp_state;

/* Single-threaded. Call reset at initialization. No transport or board I/O. */
void s16_oca_reset(void);
/* After reset, restrict setting operations to installed physical backends.
 * Metadata remains discoverable; neither board profile has a monitor mux. */
void s16_oca_board_profile(bool has_routes);
void s16_oca_poll(uint32_t now_ms);
bool s16_oca_service_preamps(uint32_t now_ms, s16_preamp_send send);
/* The desired preamp words (gain | S16_PHANTOM_BIT) AES70 exposes; the panel
 * edits the same array so both controllers see one state. */
uint8_t *s16_oca_preamps(void);
/* Desired endpoints, not live connections. Slot 0=TX A inputs 1..8,
 * 1=TX B inputs 9..16, 2=RX XLR Out 1..8.
 * Numeric IPv4 (239.1.2.3 = 0xef010203); accept 224/4 or zero (disabled). Ports 1..65535
 * persist while disabled. Reset selects group zero and port 5004 in every slot.
 * Both outputs required. */
bool s16_oca_stream(unsigned slot, uint32_t *group, uint16_t *port);

/* Flat root membership. Out-of-range index -> 0; unknown object -> NULL.
 * Role text is valid until the next role lookup/call. */
size_t s16_oca_count(void);
uint32_t s16_oca_number(size_t index);
const char *s16_oca_role(uint32_t ono);
const uint16_t *s16_oca_class(uint32_t ono, size_t *nfields);

/* OCP.1 encoded method parameters/results only, network byte order. Both
 * result counters are required; errors return zero results and bytes. */
uint8_t s16_oca_call(uint32_t ono, uint16_t level, uint16_t method, uint8_t nparams,
                     const uint8_t *args, size_t len, uint8_t *out, size_t cap,
                     size_t *written, uint8_t *nresult);

#endif
