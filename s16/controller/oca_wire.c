#include "oca_wire.h"

/* OCP.1 (AES70-3). Layout cross-checked against DeutscheSoft/AES70.js
 * efcb8343, src/OCP1/{encode_message,command,response,keepalive}.js. */
enum { HEADER = 10, COMMAND = 17, RESPONSE = 10, SUBSCRIPTION_MANAGER = 4, ROOT_BLOCK = 100 };
enum { OK = 0, DEVICE_ERROR = 2, BAD_ONO = 5, PARAMETER_ERROR = 6,
       NOT_IMPLEMENTED = 8, INVALID_REQUEST = 9, OVERFLOW = 14, OUT_OF_MEMORY = 16 };

static uint16_t u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t u32(const uint8_t *p)
{
    return ((uint32_t)u16(p) << 16) | u16(p + 2);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)(v >> 16));
    put16(p + 2, (uint16_t)v);
}

static uint8_t class_id(const uint16_t *fields, size_t n, uint8_t *out,
                        size_t cap, size_t *written)
{
    if (!fields || !n) return DEVICE_ERROR;
    if (cap < 4 || n > (cap - 4) / 2) return OVERFLOW;
    put16(out, (uint16_t)n);
    for (size_t i = 0; i < n; i++) put16(out + 2 + i * 2, fields[i]);
    put16(out + 2 + n * 2, 1); /* ClassVersion, not OCP.1 protocolVersion. */
    *written = 4 + n * 2;
    return OK;
}

static uint8_t members(uint8_t *out, size_t cap, size_t *written)
{
    size_t total = s16_oca_count(), pos = 2;
    uint16_t count = 0;
    if (cap < 2 || total > UINT16_MAX) return OVERFLOW;
    for (size_t i = 0; i < total; i++) {
        uint32_t ono = s16_oca_number(i);
        if (ono == ROOT_BLOCK) continue;
        size_t n = 0, size;
        const uint16_t *fields = s16_oca_class(ono, &n);
        if (!fields) return DEVICE_ERROR;
        /* Managers (class 1.3.*) are not action objects of the root block. */
        if (n >= 2 && fields[0] == 1 && fields[1] == 3) continue;
        if (cap - pos < 4) return OVERFLOW;
        put32(out + pos, ono);
        pos += 4;
        uint8_t status = class_id(fields, n, out + pos, cap - pos, &size);
        if (status != OK) return status;
        pos += size;
        count++;
    }
    put16(out, count);
    *written = pos;
    return OK;
}

static uint8_t role(uint32_t ono, uint8_t *out, size_t cap, size_t *written)
{
    const char *s = s16_oca_role(ono);
    if (!s) return DEVICE_ERROR;
    if (cap < 2) return OVERFLOW;
    size_t pos = 2;
    uint16_t chars = 0;
    while (*s) {
        if (pos == cap) return OVERFLOW;
        uint8_t c = (uint8_t)*s++;
        if ((c & 0xc0) != 0x80) chars++; /* UTF-8 code points, not bytes. */
        out[pos++] = c;
    }
    put16(out, chars);
    *written = pos;
    return OK;
}

/* All subscribable S16 leaf classes expose 5p1 through 5m1, returning
 * either a boolean or three equal-width scalars (current, min, max). Use
 * the real getter: board restrictions and applied SRAM remain authoritative. */
static uint8_t snapshot(uint32_t emitter, uint8_t data[12], uint8_t *count, size_t *width)
{
    size_t bytes = 0;
    uint8_t status = s16_oca_call(emitter, 5, 1, 0, NULL, 0, data, 12, &bytes, count);
    if (status) return status;
    if ((*count != 1 && *count != 3) || bytes > 12 || bytes % *count) return DEVICE_ERROR;
    *width = bytes / *count;
    return *width == 1 || *width == 2 || *width == 4 ? OK : DEVICE_ERROR;
}

static int same(const uint8_t *a, const uint8_t *b, size_t len)
{
    while (len--) if (*a++ != *b++) return 0;
    return 1;
}

/* AES70.js efcb8343 OcaSubscriptionManager 3m1/3m2. Only Normal delivery
 * on the control session; never interpret destination bytes as an address. */
static uint8_t subscribe(struct s16_oca_session *session, uint8_t version, uint16_t method,
                         uint8_t np, const uint8_t *p, size_t len)
{
    if (!session) return NOT_IMPLEMENTED;
    int add = method == 1;
    if (np != (add ? 5 : 2) || (add ? len < 21 : len != 16)) return PARAMETER_ERROR;
    uint32_t emitter = u32(p);
    if (u32(p + 4) != 0x00010001u) return NOT_IMPLEMENTED; /* PropertyChanged */
    unsigned ctx = 0;
    if (add) {
        ctx = u16(p + 16);
        if (len < 21u + ctx || len != 21u + ctx + u16(p + 19 + ctx)) return PARAMETER_ERROR;
        if (ctx > S16_OCA_CONTEXT_MAX || p[18 + ctx] != 1 || u16(p + 19 + ctx))
            return PARAMETER_ERROR;
    }
    struct s16_oca_subscription *free_slot = NULL;
    for (unsigned i = 0; i < S16_OCA_SUBSCRIPTIONS; ++i) {
        struct s16_oca_subscription *s = &session->sub[i];
        if (!s->emitter) { if (!free_slot) free_slot = s; continue; }
        if (s->emitter != emitter || !same(s->subscriber, p + 8, 8)) continue;
        if (!add) s->emitter = 0;
        return OK; /* Duplicate add: preserve context and pending changes. */
    }
    if (!add) return INVALID_REQUEST;
    size_t n, width;
    if (!s16_oca_class(emitter, &n)) return BAD_ONO;
    if (n != 5) return NOT_IMPLEMENTED;
    if (!free_slot) return OUT_OF_MEMORY;
    uint8_t count;
    uint8_t status = snapshot(emitter, free_slot->last, &count, &width);
    if (status) return status;
    free_slot->emitter = emitter;
    free_slot->version = version;
    free_slot->context_len = (uint8_t)ctx;
    free_slot->next_field = 0;
    for (unsigned i = 0; i < 8; ++i) free_slot->subscriber[i] = p[8+i];
    for (unsigned i = 0; i < ctx; ++i) free_slot->context[i] = p[18+i];
    return OK;
}

size_t s16_oca_notification(struct s16_oca_session *session, uint8_t *dst, size_t cap)
{
    if (!session || !dst) return 0;
    for (unsigned i = 0; i < S16_OCA_SUBSCRIPTIONS; ++i) {
        unsigned slot = (session->next_slot + i) % S16_OCA_SUBSCRIPTIONS;
        struct s16_oca_subscription *s = &session->sub[slot];
        uint8_t data[12], count;
        size_t width;
        if (!s->emitter || snapshot(s->emitter, data, &count, &width)) continue;
        for (unsigned j = 0; j < count; ++j) {
            unsigned field = (s->next_field + j) % count;
            size_t offset = field * width;
            if (same(data + offset, s->last + offset, width)) continue;
            /* Notification1: callback(context, event data). Event is 1e1,
             * data is (5p1, typed scalar, OcaPropertyChangeType). */
            size_t len = 38 + s->context_len + width;
            if (cap < len) return 0;
            dst[0] = 0x3b; put16(dst + 1, s->version); put32(dst + 3, (uint32_t)len - 1);
            dst[7] = 2; put16(dst + 8, 1); put32(dst + 10, (uint32_t)len - HEADER);
            for (unsigned k = 0; k < 8; ++k) dst[14+k] = s->subscriber[k];
            dst[22] = 2; put16(dst + 23, s->context_len);
            for (unsigned k = 0; k < s->context_len; ++k) dst[25+k] = s->context[k];
            uint8_t *event = dst + 25 + s->context_len;
            put32(event, s->emitter); put32(event + 4, 0x00010001); put32(event + 8, 0x00050001);
            for (size_t k = 0; k < width; ++k) event[12+k] = s->last[offset+k] = data[offset+k];
            event[12+width] = (uint8_t)(field + 1); /* Current/Min/MaxChanged */
            s->next_field = (uint8_t)(field + 1);
            session->next_slot = (slot + 1) % S16_OCA_SUBSCRIPTIONS;
            return len;
        }
    }
    return 0;
}

static uint8_t dispatch(struct s16_oca_session *session, uint8_t version,
                        const uint8_t *cmd, size_t cmdlen, uint8_t *out,
                        size_t cap, size_t *written, uint8_t *nresult)
{
    uint32_t ono = u32(cmd + 8);
    uint16_t level = u16(cmd + 12), method = u16(cmd + 14);
    size_t n = 0;
    const uint16_t *fields = s16_oca_class(ono, &n);
    if (!fields) return BAD_ONO;
    if (ono == SUBSCRIPTION_MANAGER && level == 3 && (method == 1 || method == 2))
        return subscribe(session, version, method, cmd[16], cmd + COMMAND, cmdlen - COMMAND);
    if ((level == 1 && (method == 1 || method == 5)) ||
        (ono == ROOT_BLOCK && level == 3 && method == 5)) {
        if (cmd[16] || cmdlen != COMMAND) return PARAMETER_ERROR;
        *nresult = 1;
        if (level == 3) return members(out, cap, written);
        if (method == 1) return class_id(fields, n, out, cap, written);
        return role(ono, out, cap, written);
    }
    return s16_oca_call(ono, level, method, cmd[16], cmd + COMMAND,
                        cmdlen - COMMAND, out, cap, written, nresult);
}

size_t s16_oca_session_pdu(struct s16_oca_session *session, const uint8_t *src, size_t len,
                           uint8_t *dst, size_t cap)
{
    if (!src || len < HEADER || len > S16_OCA_MAX_PDU || src[0] != 0x3b ||
        u16(src + 1) < 1 || u16(src + 1) > 4 || u32(src + 3) != len - 1) return 0;
    uint8_t type = src[7];
    uint16_t count = u16(src + 8);
    if (type == 4) {
        if (count != 1 || !dst || cap < len) return 0;
        if (!((len == 12 && u16(src + HEADER)) || (len == 14 && u32(src + HEADER)))) return 0;
        for (size_t i = 0; i < len; i++) dst[i] = src[i];
        return len;
    }
    if (type > 1 || !count) return 0;

    /* Validate the complete message before any command can change state. */
    size_t pos = HEADER;
    for (size_t i = 0; i < count; i++) {
        if (len - pos < COMMAND) return 0;
        size_t size = u32(src + pos);
        if (size < COMMAND || size > len - pos || (!src[pos + 16] && size != COMMAND)) return 0;
        pos += size;
    }
    if (pos != len) return 0;
    if (cap > S16_OCA_MAX_PDU) cap = S16_OCA_MAX_PDU;
    if (type && (!dst || cap < HEADER + RESPONSE * (size_t)count)) return 0;

    pos = HEADER;
    size_t used = HEADER;
    for (size_t i = 0; i < count; i++) {
        size_t size = u32(src + pos), written = 0;
        uint8_t discard, nresult = 0;
        /* Reserve a status-only response for each subsequent command. */
        size_t room = type ? cap - used - RESPONSE * (count - i) : 0;
        uint8_t status = dispatch(session, src[2], src + pos, size, type ? dst + used + RESPONSE : &discard,
                                  room, &written, &nresult);
        if (type) {
            if (written > room) status = OVERFLOW;
            if (status != OK) { written = 0; nresult = 0; }
            put32(dst + used, (uint32_t)(RESPONSE + written));
            put32(dst + used + 4, u32(src + pos + 4));
            dst[used + 8] = status;
            dst[used + 9] = nresult;
            used += RESPONSE + written;
        }
        pos += size;
    }
    if (!type) return 0;
    dst[0] = 0x3b;
    put16(dst + 1, u16(src + 1));
    put32(dst + 3, (uint32_t)(used - 1));
    dst[7] = 3;
    put16(dst + 8, count);
    return used;
}

size_t s16_oca_pdu(const uint8_t *src, size_t len, uint8_t *dst, size_t cap)
{
    return s16_oca_session_pdu(NULL, src, len, dst, cap);
}
