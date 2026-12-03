#include "oca_model.h"
#include "controller.h"

/* Reference: DeutscheSoft/AES70.js efcb8343, src/controller/ControlClasses
 * and src/OCP1/OcaManagerDescriptor.js. The abstract OcaBasicActuator is
 * 1.1.1.1 and has no methods. Its concrete leaves implement 5.1 and 5.2.
 * The wire layer supplies OcaRoot.GetClassIdentification/GetRole and
 * OcaBlock.GetMembers from the metadata below. */
enum { OK = 0, BAD_ONO = 5, PARAMETER_ERROR = 6, OUT_OF_RANGE = 7,
       NOT_IMPLEMENTED = 8, BAD_METHOD = 11, BUFFER_OVERFLOW = 14 };

static uint8_t desired[S16_PREAMP_CHANNELS];
struct s16_preamp s16_preamp_state; /* Shared SRAM policy inspected by the image check. */
static struct { uint8_t source, channel; bool stereo; } monitor;
static struct { uint32_t group; uint16_t port; } streams[S16_OCA_STREAM_COUNT];
static bool board, routes;

void s16_oca_board_profile(bool has_routes)
{
    board = true;
    routes = has_routes;
}

struct s16_oca_monitor s16_oca_desired_monitor(void)
{
    return (struct s16_oca_monitor){monitor.source, monitor.channel,
                                   monitor.stereo ? monitor.channel + 1 : 0};
}

void s16_oca_reset(void)
{
    board = routes = false;
    for (unsigned i = 0; i < S16_PREAMP_CHANNELS; ++i) {
        desired[i] = 0;
        s16_preamp_state.applied[i] = 0;
    }
    s16_preamp_state.has_enabled = false;
    s16_preamp_state.last_enable = 0;
    monitor.source = 0;
    monitor.channel = 1;
    monitor.stereo = false;
    for (unsigned i = 0; i < S16_OCA_STREAM_COUNT; ++i) {
        streams[i].group = 0;
        streams[i].port = 5004;
    }
}

void s16_oca_poll(uint32_t now_ms)
{
    s16_preamp_poll(&s16_preamp_state, now_ms, desired);
}

uint8_t *s16_oca_preamps(void) { return desired; }

bool s16_oca_service_preamps(uint32_t now_ms, s16_preamp_send send)
{
    return send && s16_preamp_service(&s16_preamp_state, now_ms, desired, send);
}

bool s16_oca_stream(unsigned slot, uint32_t *group, uint16_t *port)
{
    if (slot >= S16_OCA_STREAM_COUNT || !group || !port) return false;
    *group = streams[slot].group;
    *port = streams[slot].port;
    return true;
}

size_t s16_oca_count(void) { return S16_OCA_MONITOR_STEREO - S16_OCA_GAIN + 1; }

uint32_t s16_oca_number(size_t index)
{
    return index < s16_oca_count() ? S16_OCA_GAIN + (uint32_t)index : 0;
}

static const uint16_t manager[] = {1,3,1}, subscription[] = {1,3,4}, block[] = {1,1,3};
static const uint16_t act_bool[] = {1,1,1,1,1}, act_u8[] = {1,1,1,1,6},
                      act_u16[] = {1,1,1,1,7}, act_u32[] = {1,1,1,1,8};
static const uint16_t sense_bool[] = {1,1,2,1,1}, sense_u8[] = {1,1,2,1,6};

static bool is_stream_port(uint32_t ono)
{
    return ono == S16_OCA_RX_PORT || ono == S16_OCA_TX_A_PORT ||
           ono == S16_OCA_TX_B_PORT;
}

const uint16_t *s16_oca_class(uint32_t ono, size_t *nfields)
{
    if (!nfields) return NULL;
    *nfields = 3;
    if (ono == S16_OCA_DEVICE_MANAGER) return manager;
    if (ono == S16_OCA_SUBSCRIPTION_MANAGER) return subscription;
    if (ono == S16_OCA_ROOT) return block;
    if (ono < S16_OCA_GAIN || ono > S16_OCA_MONITOR_STEREO) {
        *nfields = 0;
        return NULL;
    }
    *nfields = 5;
    if (ono == S16_OCA_MONITOR_STEREO) return act_bool;
    if (ono < S16_OCA_PHANTOM) return act_u8;
    if (ono < S16_OCA_GAIN_APPLIED) return act_bool;
    if (ono < S16_OCA_PHANTOM_APPLIED) return sense_u8;
    if (ono < S16_OCA_MONITOR_SOURCE) return sense_bool;
    if (ono < S16_OCA_RX_GROUP) return act_u8;
    return is_stream_port(ono) ? act_u16 : act_u32;
}

static const char manager_name[] = "DeviceManager";
static const char sub_name[] = "SubscriptionManager";

const char *s16_oca_role(uint32_t ono)
{
    static const char *const input_roles[] = {"Desired gain index", "Desired phantom",
                                              "Applied gain index", "Applied phantom"};
    static const char *const other_roles[] = {"Monitor source", "Monitor channel",
        "RX multicast group", "RX UDP port", "TX A multicast group", "TX A UDP port",
        "TX B multicast group", "TX B UDP port", "Monitor stereo"};
    static char input_role[32];
    if (ono == S16_OCA_DEVICE_MANAGER) return manager_name;
    if (ono == S16_OCA_SUBSCRIPTION_MANAGER) return sub_name;
    if (ono == S16_OCA_ROOT) return "Root";
    if (ono < S16_OCA_GAIN || ono > S16_OCA_MONITOR_STEREO) return NULL;
    if (ono >= S16_OCA_MONITOR_SOURCE) return other_roles[ono - S16_OCA_MONITOR_SOURCE];

    unsigned index = ono - S16_OCA_GAIN, ch = index % S16_PREAMP_CHANNELS + 1;
    const char *prefix = input_roles[index / S16_PREAMP_CHANNELS];
    char *p = input_role;
    while (*prefix) *p++ = *prefix++;
    *p++ = ' ';
    *p++ = '0' + ch / 10;
    *p++ = '0' + ch % 10;
    *p = 0;
    return input_role;
}

static void put(uint8_t *out, unsigned width, uint32_t value)
{
    while (width) {
        out[--width] = (uint8_t)value;
        value >>= 8;
    }
}

static size_t put_string(uint8_t *out, const char *s, size_t len)
{
    put(out, 2, (uint32_t)len);
    for (size_t i = 0; i < len; ++i) out[2+i] = (uint8_t)s[i];
    return 2 + len;
}

static uint8_t manager_get(uint16_t method, uint8_t *out, size_t cap, size_t *written)
{
    static const char device_name[] = "S16 control model";
    if (method == 4) {
        if (cap < sizeof device_name + 1) return BUFFER_OVERFLOW;
        *written = put_string(out, device_name, sizeof device_name - 1);
    } else {
        size_t pos = 2;
        if (cap < 2 + 2*16 + sizeof manager_name - 1 + sizeof sub_name - 1)
            return BUFFER_OVERFLOW;
        put(out, 2, 2);
        for (unsigned i = 0; i < 2; ++i) {
            put(out + pos, 4, i ? S16_OCA_SUBSCRIPTION_MANAGER : S16_OCA_DEVICE_MANAGER);
            pos += 4;
            pos += put_string(out + pos, i ? sub_name : manager_name,
                              i ? sizeof sub_name - 1 : sizeof manager_name - 1);
            put(out + pos, 2, 3);
            const uint16_t *cls = i ? subscription : manager;
            for (unsigned j = 0; j < 3; ++j) put(out + pos + 2 + 2*j, 2, cls[j]);
            put(out + pos + 8, 2, S16_OCA_CLASS_VERSION);
            pos += 10;
        }
        *written = pos;
    }
    return OK;
}

/* Convert a stream setting's ONo to its model slot (TX A/B, RX XLR Out 1..8). */
static unsigned stream_slot(uint32_t ono)
{
    if (ono < S16_OCA_TX_A_GROUP) return 2;
    return ono < S16_OCA_TX_B_GROUP ? 0 : 1;
}

static unsigned last_monitor_start(void)
{
    return (monitor.source ? 8u : 16u) - monitor.stereo;
}

static uint32_t setting(uint32_t ono, uint32_t *min, uint32_t *max)
{
    unsigned ch = (ono - S16_OCA_GAIN) % S16_PREAMP_CHANNELS;
    *min = 0;
    if (ono < S16_OCA_MONITOR_SOURCE) {
        uint8_t word = ono < S16_OCA_GAIN_APPLIED ? desired[ch] : s16_preamp_state.applied[ch];
        if (ono < S16_OCA_PHANTOM || (ono >= S16_OCA_GAIN_APPLIED && ono < S16_OCA_PHANTOM_APPLIED)) {
            *max = 19;
            return word & ~S16_PHANTOM_BIT;
        }
        *max = 1;
        return !!(word & S16_PHANTOM_BIT);
    }
    if (ono == S16_OCA_MONITOR_SOURCE) {
        *max = 1;
        return monitor.source;
    }
    if (ono == S16_OCA_MONITOR_STEREO) {
        *max = 1;
        return monitor.stereo;
    }
    if (ono == S16_OCA_MONITOR_CHANNEL) {
        *min = 1;
        *max = last_monitor_start();
        return monitor.channel;
    }
    if (is_stream_port(ono)) {
        *min = 1;
        *max = UINT16_MAX;
        return streams[stream_slot(ono)].port;
    }
    *max = 0xefffffff;
    return streams[stream_slot(ono)].group;
}

static uint8_t set(uint32_t ono, uint32_t value)
{
    unsigned ch = (ono - S16_OCA_GAIN) % S16_PREAMP_CHANNELS;
    if (ono < S16_OCA_PHANTOM) {
        desired[ch] = (desired[ch] & S16_PHANTOM_BIT) | (uint8_t)value;
    } else if (ono < S16_OCA_GAIN_APPLIED) {
        desired[ch] = (desired[ch] & ~S16_PHANTOM_BIT) | (value ? S16_PHANTOM_BIT : 0);
    } else if (ono == S16_OCA_MONITOR_SOURCE || ono == S16_OCA_MONITOR_STEREO) {
        if (ono == S16_OCA_MONITOR_SOURCE) monitor.source = (uint8_t)value;
        else monitor.stereo = value != 0;
        unsigned last = last_monitor_start();
        if (monitor.channel > last) monitor.channel = (uint8_t)last;
    } else if (ono == S16_OCA_MONITOR_CHANNEL) {
        monitor.channel = (uint8_t)value;
    } else if (is_stream_port(ono)) {
        streams[stream_slot(ono)].port = (uint16_t)value;
    } else {
        if (value && (value >> 28) != 14) return OUT_OF_RANGE;
        streams[stream_slot(ono)].group = value;
    }
    return OK;
}

uint8_t s16_oca_call(uint32_t ono, uint16_t level, uint16_t method, uint8_t nparams,
                     const uint8_t *args, size_t len, uint8_t *out, size_t cap,
                     size_t *written, uint8_t *nresult)
{
    if (!written || !nresult) return PARAMETER_ERROR;
    *written = 0;
    *nresult = 0;
    if ((len && !args) || (cap && !out)) return PARAMETER_ERROR;
    size_t n;
    const uint16_t *cls = s16_oca_class(ono, &n);
    if (!cls) return BAD_ONO;
    if (cls == manager && level == 3 && (method == 4 || method == 19)) {
        if (nparams || len) return PARAMETER_ERROR;
        uint8_t status = manager_get(method, out, cap, written);
        if (status == OK) *nresult = 1;
        return status;
    }
    if (cls != manager && cls != subscription && level == 2 && method == 10) { /* OcaWorker.GetOwner */
        if (nparams || len) return PARAMETER_ERROR;
        if (cap < 4) return BUFFER_OVERFLOW;
        put(out, 4, cls == block ? 0 : S16_OCA_ROOT);
        *written = 4;
        *nresult = 1;
        return OK;
    }
    if (level != 5 || n != 5) return level <= n ? NOT_IMPLEMENTED : BAD_METHOD;
    if (board && ono >= S16_OCA_MONITOR_SOURCE && (method == 1 || method == 2) &&
        (!routes || ono < S16_OCA_RX_GROUP || ono == S16_OCA_MONITOR_STEREO))
        return NOT_IMPLEMENTED;
    bool boolean = cls == act_bool || cls == sense_bool;
    unsigned width = cls == act_u16 ? 2 : cls == act_u32 ? 4 : 1;
    uint32_t min, max, current = setting(ono, &min, &max);
    if (method == 1) {
        if (nparams || len) return PARAMETER_ERROR;
        unsigned count = boolean ? 1 : 3;
        if (cap < count * width) return BUFFER_OVERFLOW;
        put(out, width, current);
        if (!boolean) {
            put(out + width, width, min);
            put(out + 2*width, width, max);
        }
        *written = count * width;
        *nresult = (uint8_t)count;
        return OK;
    }
    if (method != 2 || cls == sense_bool || cls == sense_u8) return BAD_METHOD;
    if (nparams != 1 || len != width) return PARAMETER_ERROR;
    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i) value = (value << 8) | args[i];
    if (value < min || value > max) return OUT_OF_RANGE;
    return set(ono, value);
}
