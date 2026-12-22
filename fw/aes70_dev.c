/*
 * AES70 object tree of the S32 / DL32. The protocol core (OCP.1, sessions,
 * subscriptions, blocks) is the one of the AES67 project, see Makefile.
 *
 *   1     OcaDeviceManager       3  OcaFirmwareManager      4  OcaSubscriptionManager
 *   100   root block
 *   1000  "Routing"    1001..1008  OcaStringActuator, one per group of 8 destinations
 *                      ("DA 1-8", "DA 9-16", "P16 A", "P16 B", "TX 1-8" .. "TX 25-32"):
 *                      eight sources "s,s,s,s,s,s,s,s", 0 = off, 1..32 = A/D, 33..64 = AES67 RX
 *                      (S16: one object per line of model.h, sources as numbered there)
 *   2000  "Preamps"    2001..2004  "Gain 1-8" .. "Gain 25-32": eight gain steps "g,g,..", 0..19
 *                      2011..2014  "Phantom 1-8" .. "Phantom 25-32": eight values 0 / 1
 *   3000  "Streams"
 *   3100  "TX"         3110+10s "TX s+1":  +1 Active  +3 Destination (group address)
 *                                          +4 Channels ("1,2,..": TX channels 1..32)
 *   3200  "RX"         3210+10s "RX s+1":  +1 Active  +3 Address ("a.b.c.d[:port]")
 *                                          +4 ChannelMap (RX channels 1..32)  +5 OutputDelay (samples)
 *   4000  "Clock"      4010 Role  4011 OffsetNs  4012 PathDelayNs  4013 Locked  4014 Grandmaster
 *                      4021 Priority1  4022 Priority2
 *                      Only with an AES50 core in the bitstream (core version 4 and later):
 *                      4030 Source        audio clock: 0 = automatic (AES67 while its port receives,
 *                                         else the first AES50 port with a link), 1 = AES67,
 *                                         2 + k = AES50 core k. The AES50 port that is the source
 *                                         is the AES50 slave, all others are masters.
 *                      4031 ActiveSource  the source in use, coded as above, 0 = none
 *                      4040 + k "Aes50Link A" ..  OcaBooleanSensor: AES50 core k has a link
 *                                         (the sync signal of the other side is good)
 *   6000  "Build"      what the bitstream and this firmware were built with, each a list of
 *                      numbers as text (read from the FPGA: core_info, core_version, system_cfg):
 *                      6001 Core        "platform,version,lines_in,lines_out,aes50_ports,aes67"
 *                                       (platform: 3 S16, 4 DLS32; version in hex; TDM lines of 8 channels)
 *                      6002 Aes67Rx     "max_streams,channels,buffer_depth"
 *                      6003 Aes67Tx     "max_streams,channels,buffer_depth"
 *                      6004 Aes67Flags  "ptp_in_software,static_ptp_config,metering"
 *                      6005 Firmware    "tx_slots,rx_slots,inputs,max_lines": what the firmware uses / has room for
 *   5000  "Network"    5001 IPAddress  5002 MACAddress  5010 SAPAnnounce
 *
 * Object numbers and roles follow the AES67 project's own device where both
 * have the object. Nothing is stored: after a power cycle the defaults apply.
 */
#include <string.h>
#include <errno.h>
#include "aes70_model.h"
#include "aes70_net.h"
#include "dev.h"
#include "regs.h"
#include "spibone.h"
#include "ethif.h"
#include "hw.h"
#include "lwip/ip4_addr.h"

void port_assert(const char *msg);

#define N(a) (sizeof(a) / sizeof((a)[0]))
#define FW_VERSION "0.2.0"
#define OCA_VERSION 3               /* AES70-2023, also in the DNS-SD TXT record */

/* ---- classes ---- */
static const uint16_t cid_devmgr[]   = {1, 3, 1};
static const uint16_t cid_fwmgr[]    = {1, 3, 3};
static const uint16_t cid_bool_act[] = {1, 1, 1, 1, 1};
static const uint16_t cid_u8_act[]   = {1, 1, 1, 1, 6};
static const uint16_t cid_str_act[]  = {1, 1, 1, 1, 12};
static const uint16_t cid_bool_sen[] = {1, 1, 2, 1, 1};
static const uint16_t cid_i32_sen[]  = {1, 1, 2, 1, 4};
static const uint16_t cid_str_sen[]  = {1, 1, 2, 1, 12};

static int devmgr_custom(struct oca_object *, struct oca_session *, uint16_t, uint16_t, uint8_t,
                         struct ocp1_reader *, struct ocp1_writer *, uint8_t *);
static int fwmgr_custom(struct oca_object *, struct oca_session *, uint16_t, uint16_t, uint8_t,
                        struct ocp1_reader *, struct ocp1_writer *, uint8_t *);
static int sensor_custom(struct oca_object *, struct oca_session *, uint16_t, uint16_t, uint8_t,
                         struct ocp1_reader *, struct ocp1_writer *, uint8_t *);
static int string_custom(struct oca_object *, struct oca_session *, uint16_t, uint16_t, uint8_t,
                         struct ocp1_reader *, struct ocp1_writer *, uint8_t *);

/* property: level, index, type, get method, set method, flags */
static const struct oca_prop p_devmgr[]   = { { 3, 4, OCA_VT_STR, 0, 0, OCA_PF_NOTIFY } };
static const struct oca_prop p_bool_act[] = { { 5, 1, OCA_VT_BOOL, 1, 2, OCA_PF_NOTIFY } };
static const struct oca_prop p_u8_act[]   = { { 5, 1, OCA_VT_U8,   1, 2, OCA_PF_RANGE | OCA_PF_NOTIFY } };
static const struct oca_prop p_str_act[]  = { { 5, 1, OCA_VT_STR,  1, 2, OCA_PF_NOTIFY } };
static const struct oca_prop p_bool_sen[] = { { 5, 1, OCA_VT_BOOL, 1, 0, OCA_PF_NOTIFY } };
static const struct oca_prop p_i32_sen[]  = { { 5, 1, OCA_VT_I32,  1, 0, OCA_PF_RANGE | OCA_PF_NOTIFY } };
static const struct oca_prop p_str_sen[]  = { { 5, 1, OCA_VT_STR,  1, 0, OCA_PF_NOTIFY } };

static const struct oca_kind k_devmgr   = { "OcaDeviceManager",   cid_devmgr,   3, 3, OCA_BASE_MANAGER, p_devmgr, 1, devmgr_custom };
static const struct oca_kind k_fwmgr    = { "OcaFirmwareManager", cid_fwmgr,    3, 3, OCA_BASE_MANAGER, 0, 0, fwmgr_custom };
static const struct oca_kind k_bool_act = { "OcaBooleanActuator", cid_bool_act, 5, 3, OCA_BASE_WORKER, p_bool_act, 1, 0 };
static const struct oca_kind k_u8_act   = { "OcaUint8Actuator",   cid_u8_act,   5, 3, OCA_BASE_WORKER, p_u8_act,   1, 0 };
static const struct oca_kind k_str_act  = { "OcaStringActuator",  cid_str_act,  5, 3, OCA_BASE_WORKER, p_str_act,  1, string_custom };
static const struct oca_kind k_bool_sen = { "OcaBooleanSensor",   cid_bool_sen, 5, 3, OCA_BASE_WORKER, p_bool_sen, 1, sensor_custom };
static const struct oca_kind k_i32_sen  = { "OcaInt32Sensor",     cid_i32_sen,  5, 3, OCA_BASE_WORKER, p_i32_sen,  1, sensor_custom };
static const struct oca_kind k_str_sen  = { "OcaStringSensor",    cid_str_sen,  5, 3, OCA_BASE_WORKER, p_str_sen,  1, string_custom };

static int sensor_custom(struct oca_object *obj, struct oca_session *s, uint16_t level, uint16_t index,
                         uint8_t in_count, struct ocp1_reader *in, struct ocp1_writer *out, uint8_t *out_count)
{
    (void)obj; (void)s; (void)in_count; (void)in;
    if (level == 3 && index == 1) {             /* OcaSensor.GetReadingState: valid */
        ocp1_w_u8(out, 1);
        *out_count = 1;
        return OCA_STATUS_OK;
    }
    return OCA_METHOD_UNHANDLED;
}

static int string_custom(struct oca_object *obj, struct oca_session *s, uint16_t level, uint16_t index,
                         uint8_t in_count, struct ocp1_reader *in, struct ocp1_writer *out, uint8_t *out_count)
{
    int sensor = obj->kind == &k_str_sen;
    if (sensor && level == 3 && index == 1) return sensor_custom(obj, s, level, index, in_count, in, out, out_count);
    if (level == 5 && index == (sensor ? 2 : 3)) {      /* GetMaxLen */
        ocp1_w_u16(out, OCA_STR_MAX - 1);
        *out_count = 1;
        return OCA_STATUS_OK;
    }
    if (sensor && level == 5 && index == 3) return OCA_STATUS_NOT_IMPLEMENTED;
    return OCA_METHOD_UNHANDLED;
}

/* ---- lists of numbers as text ---- */
static void fmt_list(char *p, const uint8_t *v, uint32_t n, uint32_t add)
{
    *p = 0;
    for (uint32_t i = 0; i < n; i++) { if (i) *p++ = ','; p = put_dec(p, v[i] + add); }
}

/* up to `max` numbers lo..hi separated by anything; returns the count, -1 on error */
static int parse_list(const char *s, uint8_t *v, uint32_t max, uint32_t lo, uint32_t hi, uint32_t sub)
{
    uint32_t n = 0;
    for (;;) {
        uint32_t x = 0;
        while (*s && (*s < '0' || *s > '9')) s++;
        if (!*s) return (int)n;
        if (n == max) return -1;
        while (*s >= '0' && *s <= '9') { x = x * 10 + (uint32_t)(*s++ - '0'); if (x > 999) return -1; }
        if (x < lo || x > hi) return -1;
        v[n++] = (uint8_t)(x - sub);
    }
}

/* ---- preamps: arg = group of 8 inputs, + 16 for the phantom objects ---- */
static int pa_get(const struct oca_object *obj, uint8_t prop, struct oca_value *v)
{
    const uint8_t *p = &preamp[(obj->arg & 15) * 8];
    uint8_t x[8];
    (void)prop;
    for (uint32_t i = 0; i < 8; i++) x[i] = obj->arg & 16 ? (p[i] & PREAMP_PHANTOM) != 0 : p[i] & 0x7F;
    fmt_list(v->str, x, 8, 0);
    return 0;
}

static int pa_set(const struct oca_object *obj, uint8_t prop, const struct oca_value *v)
{
    uint8_t *p = &preamp[(obj->arg & 15) * 8];
    uint8_t x[8];
    (void)prop;
    if (parse_list(v->str, x, 8, 0, obj->arg & 16 ? 1 : PREAMP_GAIN_STEPS - 1, 0) != 8) return -EINVAL;
    for (uint32_t i = 0; i < 8; i++)
        p[i] = obj->arg & 16 ? (uint8_t)((p[i] & 0x7F) | (x[i] ? PREAMP_PHANTOM : 0))
                             : (uint8_t)((p[i] & PREAMP_PHANTOM) | x[i]);
    preamp_apply(preamp);
    return 0;
}

/* ---- routing: arg = group of 8 destinations ---- */
static int rt_get(const struct oca_object *obj, uint8_t prop, struct oca_value *v)
{
    (void)prop;
    fmt_list(v->str, &routing[obj->arg * 8], 8, 0);
    return 0;
}

static int rt_set(const struct oca_object *obj, uint8_t prop, const struct oca_value *v)
{
    uint8_t src[8];
    (void)prop;
    if (obj->arg >= lines_out || parse_list(v->str, src, 8, 0, lines_in * 8u, 0) != 8) return -EINVAL;
    for (uint32_t i = 0; i < 8; i++) routing_set(obj->arg * 8u + i, src[i]);
    return 0;
}

/* ---- streams: arg = slot * 8 + field ---- */
enum { F_ACTIVE = 1, F_ADDR = 3, F_CHANNELS = 4, F_DELAY = 5 };

static int tx_get(const struct oca_object *obj, uint8_t prop, struct oca_value *v)
{
    const struct tx_stream *t = &tx_streams[obj->arg >> 3];
    (void)prop;
    switch (obj->arg & 7) {
    case F_ACTIVE:   v->b = t->active; break;
    case F_ADDR:     if (t->group) put_ipaddr(v->str, t->group); break;
    case F_CHANNELS: fmt_list(v->str, t->ch, t->n, 1); break;
    default: return -EINVAL;
    }
    return 0;
}

static int tx_set(const struct oca_object *obj, uint8_t prop, const struct oca_value *v)
{
    struct tx_stream *t = &tx_streams[obj->arg >> 3];
    ip4_addr_t a;
    uint8_t ch[8] = { 0 };
    int n;
    (void)prop;
    switch (obj->arg & 7) {
    case F_ACTIVE:
        t->active = v->b;
        break;
    case F_ADDR:
        if (!ip4addr_aton(v->str, &a) || !ip4_addr_ismulticast(&a)) return -EINVAL;
        t->group = a.addr;
        break;
    case F_CHANNELS:
        n = parse_list(v->str, ch, 8, 1, 32, 1);
        if (n < 1) return -EINVAL;
        t->n = (uint8_t)n;
        memcpy(t->ch, ch, 8);
        break;
    default: return -EINVAL;
    }
    tx_apply(obj->arg >> 3);
    return 0;
}

static int rx_get(const struct oca_object *obj, uint8_t prop, struct oca_value *v)
{
    const struct rx_stream *r = &rx_streams[obj->arg >> 3];
    (void)prop;
    switch (obj->arg & 7) {
    case F_ACTIVE:   v->b = r->active; break;
    case F_ADDR:
        if (r->group) { char *p = put_ipaddr(v->str, r->group); *p++ = ':'; put_dec(p, r->port); }
        break;
    case F_CHANNELS: fmt_list(v->str, r->ch, r->n, 1); break;
    case F_DELAY:    v->u8 = r->delay; v->min = 0; v->max = 255; break;
    default: return -EINVAL;
    }
    return 0;
}

static int rx_set(const struct oca_object *obj, uint8_t prop, const struct oca_value *v)
{
    struct rx_stream *r = &rx_streams[obj->arg >> 3];
    char addr[OCA_STR_MAX];
    ip4_addr_t a;
    uint8_t ch[8] = { 0 };
    char *colon;
    int n;
    (void)prop;
    switch (obj->arg & 7) {
    case F_ACTIVE:
        if (v->b && !r->group) return -EINVAL;
        r->active = v->b;
        break;
    case F_ADDR: {
        uint32_t pn = RTP_PORT;
        memcpy(addr, v->str, sizeof addr);
        colon = addr;
        while (*colon && *colon != ':') colon++;
        if (*colon) {
            const char *d = colon + 1;
            *colon = 0;
            for (pn = 0; *d >= '0' && *d <= '9' && pn < 65536; d++) pn = pn * 10 + (uint32_t)(*d - '0');
            if (*d || !pn || pn > 65535) return -EINVAL;
        }
        if (!ip4addr_aton(addr, &a) || !a.addr) return -EINVAL;
        r->group = a.addr;
        r->port = (uint16_t)pn;
        break;
    }
    case F_CHANNELS:
        n = parse_list(v->str, ch, 8, 1, 32, 1);
        if (n < 1) return -EINVAL;
        r->n = (uint8_t)n;
        memcpy(r->ch, ch, 8);
        break;
    case F_DELAY:
        r->delay = v->u8;
        break;
    default: return -EINVAL;
    }
    rx_apply(obj->arg >> 3);
    return 0;
}

/* ---- clock and network: arg = field ---- */
enum { C_ROLE, C_OFFSET, C_DELAY, C_LOCKED, C_GM, C_PRIO1, C_PRIO2, N_IP, N_MAC, N_SAP,
       B_CORE, B_RX, B_TX, B_FLAGS, B_FW, C_SOURCE, C_ACTIVE, C_AES50_LINK /* + core */ };

/* numbers separated by commas */
static char *put_nums(char *p, const uint32_t *v, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) { if (i) *p++ = ','; p = put_dec(p, v[i]); }
    return p;
}

static int misc_get(const struct oca_object *obj, uint8_t prop, struct oca_value *v)
{
    uint32_t st, hi, lo, x[4];
    char *p = v->str;
    (void)prop;
    switch (obj->arg) {
    case C_ROLE:
        st = sb_get(A67_AES67_CSR_STATUS);
        put_str(p, st & 1u << 9 ? "leader" : st & 1u << 10 ? "follower" : "listening");
        break;
    case C_OFFSET: v->i32 = (int32_t)sb_get(A67_AES67_CSR_PTP_OFFSET); v->min = -2.0e9f; v->max = 2.0e9f; break;
    case C_DELAY:  v->i32 = (int32_t)sb_get(A67_AES67_CSR_PTP_PATH_DELAY); v->min = -2.0e9f; v->max = 2.0e9f; break;
    case C_LOCKED: v->b = sb_get(A67_AES67_CSR_STATUS) & 1; break;
    case C_GM:
        hi = sb_get(A67_AES67_CSR_PTP_LEADER_ID_HI);
        lo = sb_get(A67_AES67_CSR_PTP_LEADER_ID_LO);
        if (hi | lo) for (int i = 7; i >= 0; i--) {
            p = put_hex2(p, (uint8_t)((i > 3 ? hi : lo) >> (8 * (i & 3))));
            if (i) *p++ = '-';
        }
        break;
    case C_PRIO1: case C_PRIO2: v->u8 = ptp_prio[obj->arg - C_PRIO1]; v->min = 0; v->max = 255; break;
    case C_SOURCE: v->u8 = clk_source; v->min = 0; v->max = (float)(CLK_AES50 + aes50_ports - 1); break;
    case C_ACTIVE: v->i32 = (int32_t)(sb_get(CLKSEL_STATUS) & 0xFF); v->min = 0; v->max = (float)(CLK_AES50 + aes50_ports - 1); break;
    case N_IP:  put_ipaddr(p, netif_ip4_addr(&ethif)->addr); break;
    case N_MAC: for (int i = 0; i < 6; i++) { if (i) *p++ = ':'; p = put_hex2(p, mac[i]); } break;
    case N_SAP: v->b = sap_enabled; break;
    case B_CORE:                        /* core_info: platform, 000, aes67, aes50 ports, lines out, lines in */
        st = sb_get(OA_CORE_INFO);
        lo = sb_get(OA_CORE_VERSION);
        p = put_dec(p, st >> 24); *p++ = ',';
        for (int i = 3; i >= 0; i--) p = put_hex2(p, (uint8_t)(lo >> (8 * i)));
        *p++ = ',';
        x[0] = st & 0xFF; x[1] = st >> 8 & 0xFF; x[2] = st >> 16 & 0xF; x[3] = st >> 20 & 1;
        put_nums(p, x, 4);
        break;
    case B_RX: case B_TX:               /* system_cfg: max streams, channels, buffer depth */
        st = sb_get(obj->arg == B_RX ? A67_AES67_CSR_SYSTEM_CFG_RX : A67_AES67_CSR_SYSTEM_CFG_TX);
        x[0] = st & 0xFF; x[1] = st >> 8 & 0xFF; x[2] = st >> 16;
        put_nums(p, x, 3);
        break;
    case B_FLAGS:
        st = sb_get(A67_AES67_CSR_SYSTEM_CFG_FLAGS);
        x[0] = st & 1; x[1] = st >> 1 & 1; x[2] = st >> 2 & 1;
        put_nums(p, x, 3);
        break;
    case B_FW:
        x[0] = TX_SLOTS; x[1] = RX_SLOTS; x[2] = INPUTS; x[3] = MAX_LINES;
        put_nums(p, x, 4);
        break;
    default:
        if (obj->arg < C_AES50_LINK || obj->arg >= C_AES50_LINK + aes50_ports) return -EINVAL;
        v->b = sb_get(AES50_STATUS(obj->arg - C_AES50_LINK)) & 1;
    }
    return 0;
}

static int misc_set(const struct oca_object *obj, uint8_t prop, const struct oca_value *v)
{
    (void)prop;
    switch (obj->arg) {
    case C_PRIO1: case C_PRIO2: ptp_prio[obj->arg - C_PRIO1] = v->u8; ptp_apply(); break;
    case N_SAP: sap_enabled = v->b; break;
    case C_SOURCE: if (clk_source_set(v->u8)) return -EINVAL; break;
    default: return -EINVAL;
    }
    return 0;
}

/* ---- managers ---- */
static char dev_role[OCA_STR_MAX], dev_inventory[OCA_STR_MAX], dev_message[OCA_STR_MAX];

static int devmgr_get(const struct oca_object *obj, uint8_t prop, struct oca_value *v)
{
    (void)obj; (void)prop;
    put_str(v->str, dev_name);
    return 0;
}

static int devmgr_custom(struct oca_object *obj, struct oca_session *s, uint16_t level, uint16_t index,
                         uint8_t in_count, struct ocp1_reader *in, struct ocp1_writer *out, uint8_t *out_count)
{
    uint8_t guid[8] = { 0, 0, 0, 0, ' ', ' ', ' ', ' ' };       /* reserved, manufacturer (none), model */
    static const uint8_t oui[3] = { 0, 0, 0 };
    char tmp[OCA_STR_MAX], *p;
    int ret;

    (void)in_count;
    if (level != 3) return OCA_STATUS_BAD_METHOD;
    switch (index) {
    case 5: case 8: case 10: case 18:           /* SetDeviceName, SetDeviceRole, SetUserInventoryCode, SetMessage */
        ret = aes70_core_check_write(obj, s);
        if (ret != OCA_STATUS_OK) return ret;
        ocp1_r_str(in, tmp, sizeof tmp);
        if (in->err) return OCA_STATUS_BAD_FORMAT;
        if (index == 5) {
            if (!tmp[0] || strlen(tmp) >= DEV_NAME_MAX) return OCA_STATUS_PARAMETER_OUT_OF_RANGE;
            put_str(dev_name, tmp);
            aes70_net_renamed();
            aes70_core_refresh_object(obj->ono, aes70_now());
        } else put_str(index == 8 ? dev_role : index == 10 ? dev_inventory : dev_message, tmp);
        return OCA_STATUS_OK;
    }

    *out_count = 1;
    switch (index) {
    case 1:  ocp1_w_u16(out, OCA_VERSION); return OCA_STATUS_OK;                /* GetOcaVersion */
    case 2:                                                                     /* GetModelGUID */
        for (int i = 0; dev_model[i]; i++) guid[4 + i] = (uint8_t)dev_model[i];
        ocp1_w_raw(out, guid, sizeof guid);
        return OCA_STATUS_OK;
    case 3:                                                                     /* GetSerialNumber */
        p = tmp;
        for (int i = 0; i < 6; i++) p = put_hex2(p, mac[i]);
        ocp1_w_str(out, tmp);
        return OCA_STATUS_OK;
    case 4:  ocp1_w_str(out, dev_name); return OCA_STATUS_OK;                   /* GetDeviceName */
    case 6:                                                                     /* GetModelDescription */
        put_str(put_str(tmp, dev_model), " OpenAudioFPGA");
        ocp1_w_str(out, "OpenMixerProject"); ocp1_w_str(out, tmp); ocp1_w_str(out, FW_VERSION);
        return OCA_STATUS_OK;
    case 7:  ocp1_w_str(out, dev_role); return OCA_STATUS_OK;
    case 9:  ocp1_w_str(out, dev_inventory); return OCA_STATUS_OK;
    case 11: ocp1_w_bool(out, true); return OCA_STATUS_OK;                      /* GetEnabled */
    case 13: ocp1_w_u16(out, 0); return OCA_STATUS_OK;                          /* GetState: operational */
    case 15: ocp1_w_u8(out, 0); return OCA_STATUS_OK;                           /* GetResetCause: power on */
    case 16: *out_count = 0; return OCA_STATUS_OK;                              /* ClearResetCause */
    case 17: ocp1_w_str(out, dev_message); return OCA_STATUS_OK;
    case 19: {                                                                  /* GetManagers */
        size_t off = out->len;
        uint16_t n = 0;
        const struct oca_object *o;
        ocp1_w_u16(out, 0);
        for (int i = 0; (o = aes70_core_object_at(i)) != 0; i++) {
            if (o->kind->base != OCA_BASE_MANAGER) continue;
            ocp1_w_u32(out, o->ono);
            ocp1_w_str(out, o->kind->name);
            ocp1_w_class_id(out, o->kind->class_id, o->kind->class_id_len);
            ocp1_w_u16(out, o->kind->class_version);
            n++;
        }
        ocp1_w_patch_u16(out, off, n);
        return OCA_STATUS_OK;
    }
    case 20: ocp1_w_str(out, FW_VERSION); return OCA_STATUS_OK;                 /* GetDeviceRevisionID */
    case 21:                                                                    /* GetManufacturer */
        ocp1_w_str(out, "OpenMixerProject"); ocp1_w_raw(out, oui, 3);
        ocp1_w_str(out, ""); ocp1_w_str(out, ""); ocp1_w_str(out, "");
        return OCA_STATUS_OK;
    case 22:                                                                    /* GetProduct */
        put_str(put_str(tmp, dev_model), " OpenAudioFPGA");
        ocp1_w_str(out, tmp); ocp1_w_str(out, dev_model); ocp1_w_str(out, FW_VERSION);
        ocp1_w_str(out, "OpenMixerProject"); ocp1_w_str(out, "");
        ocp1_w_str(out, MODEL_DESCRIPTION);
        return OCA_STATUS_OK;
    case 23: ocp1_w_u8(out, 0); ocp1_w_u16(out, 0); return OCA_STATUS_OK;       /* GetOperationalState: normal */
    case 24: ocp1_w_bool(out, false); return OCA_STATUS_OK;                     /* GetLoggingEnabled */
    case 26: ocp1_w_u32(out, 0); return OCA_STATUS_OK;                          /* GetMostRecentPatchDatasetONo */
    case 12: case 14: case 25: case 27:
        *out_count = 0;
        return OCA_STATUS_NOT_IMPLEMENTED;
    }
    *out_count = 0;
    return OCA_STATUS_BAD_METHOD;
}

static int fwmgr_custom(struct oca_object *obj, struct oca_session *s, uint16_t level, uint16_t index,
                        uint8_t in_count, struct ocp1_reader *in, struct ocp1_writer *out, uint8_t *out_count)
{
    (void)obj; (void)s; (void)in_count; (void)in;
    if (level != 3) return OCA_STATUS_BAD_METHOD;
    if (index == 1) {                           /* GetComponentVersions: the application */
        ocp1_w_u16(out, 1);
        ocp1_w_u32(out, 0); ocp1_w_u32(out, 2); ocp1_w_u32(out, 0);
        ocp1_w_u16(out, 1);
        *out_count = 1;
        return OCA_STATUS_OK;
    }
    return index <= 8 ? OCA_STATUS_NOT_IMPLEMENTED : OCA_STATUS_BAD_METHOD;
}

/* ---- tree ---- */
static void add(uint32_t ono, const struct oca_kind *kind, const char *role, uint32_t owner, uint32_t arg,
                oca_get_fn get, oca_set_fn set)
{
    struct oca_object o = { .ono = ono, .kind = kind, .role = role, .owner = owner, .arg = (uint16_t)arg,
                            .lockable = set != 0, .get = get, .set = set };
    if (aes70_core_add_object(&o) < 0) port_assert("AES70_MAX_OBJECTS too small");
}

static void block(uint32_t ono, const char *role, uint32_t owner)
{
    add(ono, &oca_kind_block, role, owner, 0, 0, 0);
}

void aes70_dev_build(void)
{
#ifdef MODEL_S16
    static const char *const rt[MAX_LINES] = { "DA 1-8", "Aux 1-8", "Phones",
                                           "A50 1-8", "A50 9-16", "A50 17-24", "A50 25-32", "A50 33-40", "A50 41-48",
                                           "TX 1-8", "TX 9-16", "TX 17-24", "TX 25-32" };
#else
    static const char *const rt[MAX_LINES] = { "DA 1-8", "DA 9-16", "P16 A", "P16 B", "TX 1-8", "TX 9-16", "TX 17-24", "TX 25-32",
                                               "A50 1-8", "A50 9-16", "A50 17-24", "A50 25-32", "A50 33-40", "A50 41-48" };
#endif
    static const char *const pg[4] = { "Gain 1-8", "Gain 9-16", "Gain 17-24", "Gain 25-32" };
    static const char *const pp[4] = { "Phantom 1-8", "Phantom 9-16", "Phantom 17-24", "Phantom 25-32" };
    static const char *const txn[4] = { "TX 1", "TX 2", "TX 3", "TX 4" };
    static const char *const rxn[8] = { "RX 1", "RX 2", "RX 3", "RX 4", "RX 5", "RX 6", "RX 7", "RX 8" };

    aes70_core_init();
    add(OCA_ONO_DEVICE_MANAGER, &k_devmgr, "DeviceManager", 0, 0, devmgr_get, 0);
    aes70_core_find(OCA_ONO_DEVICE_MANAGER)->lockable = true;
    add(OCA_ONO_FIRMWARE_MANAGER, &k_fwmgr, "FirmwareManager", 0, 0, 0, 0);
    add(OCA_ONO_SUBSCRIPTION_MANAGER, &oca_kind_subscription_manager, "SubscriptionManager", 0, 0, 0, 0);
    block(OCA_ONO_ROOT_BLOCK, "Root", 0);

    block(1000, "Routing", OCA_ONO_ROOT_BLOCK);
    /* one object per output line of the bitstream (all of them while the FPGA did not answer) */
    for (uint32_t i = 0; i < (lines_out ? lines_out : MAX_LINES); i++) add(1001 + i, &k_str_act, rt[i], 1000, i, rt_get, rt_set);

    block(2000, "Preamps", OCA_ONO_ROOT_BLOCK);
    for (uint32_t i = 0; i < INPUTS / 8; i++) {
        add(2001 + i, &k_str_act, pg[i], 2000, i,      pa_get, pa_set);
        add(2011 + i, &k_str_act, pp[i], 2000, i + 16, pa_get, pa_set);
    }

    block(3000, "Streams", OCA_ONO_ROOT_BLOCK);
    block(3100, "TX", 3000);
    for (uint32_t s = 0; s < TX_SLOTS; s++) {
        uint32_t b = 3110 + 10 * s;
        block(b, txn[s], 3100);
        add(b + 1, &k_bool_act, "Active",      b, s * 8 + F_ACTIVE,   tx_get, tx_set);
        add(b + 3, &k_str_act,  "Destination", b, s * 8 + F_ADDR,     tx_get, tx_set);
        add(b + 4, &k_str_act,  "Channels",    b, s * 8 + F_CHANNELS, tx_get, tx_set);
    }
    block(3200, "RX", 3000);
    for (uint32_t s = 0; s < RX_SLOTS; s++) {
        uint32_t b = 3210 + 10 * s;
        block(b, rxn[s], 3200);
        add(b + 1, &k_bool_act, "Active",      b, s * 8 + F_ACTIVE,   rx_get, rx_set);
        add(b + 3, &k_str_act,  "Address",     b, s * 8 + F_ADDR,     rx_get, rx_set);
        add(b + 4, &k_str_act,  "ChannelMap",  b, s * 8 + F_CHANNELS, rx_get, rx_set);
        add(b + 5, &k_u8_act,   "OutputDelay", b, s * 8 + F_DELAY,    rx_get, rx_set);
    }

    block(4000, "Clock", OCA_ONO_ROOT_BLOCK);
    add(4010, &k_str_sen,  "Role",        4000, C_ROLE,   misc_get, 0);
    add(4011, &k_i32_sen,  "OffsetNs",    4000, C_OFFSET, misc_get, 0);
    add(4012, &k_i32_sen,  "PathDelayNs", 4000, C_DELAY,  misc_get, 0);
    add(4013, &k_bool_sen, "Locked",      4000, C_LOCKED, misc_get, 0);
    add(4014, &k_str_sen,  "Grandmaster", 4000, C_GM,     misc_get, 0);
    add(4021, &k_u8_act,   "Priority1",   4000, C_PRIO1,  misc_get, misc_set);
    add(4022, &k_u8_act,   "Priority2",   4000, C_PRIO2,  misc_get, misc_set);
    if (aes50_ports) {
        static const char *const link[MAX_AES50] = { "Aes50Link A", "Aes50Link B", "Aes50Link C", "Aes50Link D" };
        add(4030, &k_u8_act,   "Source",       4000, C_SOURCE, misc_get, misc_set);
        add(4031, &k_i32_sen,  "ActiveSource", 4000, C_ACTIVE, misc_get, 0);
        for (uint32_t k = 0; k < aes50_ports; k++) add(4040 + k, &k_bool_sen, link[k], 4000, C_AES50_LINK + k, misc_get, 0);
    }

    block(5000, "Network", OCA_ONO_ROOT_BLOCK);
    add(5001, &k_str_sen,  "IPAddress",   5000, N_IP,  misc_get, 0);
    add(5002, &k_str_sen,  "MACAddress",  5000, N_MAC, misc_get, 0);
    add(5010, &k_bool_act, "SAPAnnounce", 5000, N_SAP, misc_get, misc_set);

    block(6000, "Build", OCA_ONO_ROOT_BLOCK);
    add(6001, &k_str_sen,  "Core",        6000, B_CORE,  misc_get, 0);
    add(6002, &k_str_sen,  "Aes67Rx",     6000, B_RX,    misc_get, 0);
    add(6003, &k_str_sen,  "Aes67Tx",     6000, B_TX,    misc_get, 0);
    add(6004, &k_str_sen,  "Aes67Flags",  6000, B_FLAGS, misc_get, 0);
    add(6005, &k_str_sen,  "Firmware",    6000, B_FW,    misc_get, 0);
}
