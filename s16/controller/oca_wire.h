#ifndef S16_OCA_WIRE_H
#define S16_OCA_WIRE_H

#include <stddef.h>
#include <stdint.h>

/* Includes the TCP sync byte. The transport must reassemble exactly one frame
 * (1 + the big-endian messageSize at offset 3) before calling. */
#define S16_OCA_MAX_PDU 4096u

/* src and dst must not overlap. Returns the frame length in dst, or 0 for
 * invalid input, insufficient header space, or a no-response command.
 * KeepAlive replies use the peer's interval; session timers belong to transport. */
size_t s16_oca_pdu(const uint8_t *src, size_t len, uint8_t *dst, size_t cap);

/* Zero-initialized, fixed-session EV1 state. Each slot remembers the last
 * delivered scalar (including getter limits); pending changes coalesce to
 * the latest observable value. No heap, unbounded FIFO or lost dirty bits. */
enum { S16_OCA_SUBSCRIPTIONS = 8, S16_OCA_CONTEXT_MAX = 4 };
struct s16_oca_subscription {
    uint32_t emitter;
    uint8_t subscriber[8], context[S16_OCA_CONTEXT_MAX], context_len, version;
    uint8_t last[12], next_field;
};
struct s16_oca_session {
    struct s16_oca_subscription sub[S16_OCA_SUBSCRIPTIONS];
    unsigned next_slot;
};
size_t s16_oca_session_pdu(struct s16_oca_session *, const uint8_t *src,
                           size_t len, uint8_t *dst, size_t cap);
/* Writes/consumes at most one notification. No consumption if it won't fit. */
size_t s16_oca_notification(struct s16_oca_session *, uint8_t *dst, size_t cap);

/* Model ABI. Enumeration is stable during a call. Unknown class: return NULL.
 * Roles are NUL-terminated UTF-8. Class IDs are host-order OcaUint16 fields;
 * the supported class version is 1. */
extern size_t s16_oca_count(void);
extern uint32_t s16_oca_number(size_t index);
extern const char *s16_oca_role(uint32_t ono);
extern const uint16_t *s16_oca_class(uint32_t ono, size_t *nfields);
/* args and result are OCP.1 parameters in network byte order. Never write
 * beyond cap; setters with no return parameters must work with cap == 0. */
extern uint8_t s16_oca_call(uint32_t ono, uint16_t level, uint16_t method,
                            uint8_t nparams, const uint8_t *args, size_t len,
                            uint8_t *out, size_t cap, size_t *written, uint8_t *nresult);

#endif
