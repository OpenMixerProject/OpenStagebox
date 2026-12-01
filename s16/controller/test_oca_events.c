#include "oca_model.h"
#include "oca_udp.h"
#include <assert.h>
#include <string.h>

/* Exercise the real fixed-peer adapter, wire codec, model and applied policy. */
static struct s16_oca_udp peer = {.mac={2,0,0,0,0,16}, .ip=0xc0000210,
    .peer_ip=0xc0000201, .port=65000, .peer_port=50000};
static uint8_t reply[S16_PACKET_MAX];
static unsigned handle, port;
static size_t len;

static unsigned sum(const uint8_t *p, unsigned n)
{
    unsigned v = 0;
    for (unsigned i = 0; i < n; ++i) v += (unsigned)p[i] << (i % 2 ? 0 : 8);
    return v;
}

static void put(uint8_t *p, unsigned v) { p[0] = v >> 8; p[1] = v; }

static uint8_t command(unsigned ono, unsigned level, unsigned method, unsigned count,
                       const uint8_t *args, unsigned bytes, unsigned ingress)
{
    uint8_t f[128] = {2,0,0,0,0,16, 2,0,0,0,0,1, 8,0, 0x45,0,0,0,0,0,0x40,0,64,17,
        0,0,192,0,2,1,192,0,2,16, 0xc3,0x50,0xfd,0xe8,0,0,0,0,
        59,0,4,0,0,0,0,1,0,1};
    unsigned n = 69 + bytes;
    assert(n <= sizeof f && handle < 65535);
    put(f+16,n-14); put(f+38,n-34); put(f+47,n-43); put(f+54,n-52);
    put(f+58,++handle); put(f+62,ono); put(f+64,level); put(f+66,method);
    f[68]=count;
    memcpy(f+69,args,bytes);
    put(f+24,65535 - sum(f+14,20)%65535);
    put(f+40,65535 - (sum(f+26,8) + 17 + n-34 + sum(f+34,n-34))%65535);
    assert(s16_oca_udp_dispatch(&peer, f, n, ingress, reply, sizeof reply, &len));
    assert(len == 62 && reply[49] == 3 && reply[59] == (uint8_t)handle && !reply[61]);
    return reply[60];
}

static uint8_t args[] = {0,0,3,232, 0,1,0,1, 0,0,4,31,0,1,0,1,
    0,4,222,173,190,239, 1,0,0};

static uint8_t subscribe(unsigned ono, bool add)
{
    put(args+2,ono);
    return command(4,3,add ? 1 : 2,add ? 5 : 2,args,add ? sizeof args : 16,1);
}

static void set(unsigned ono, unsigned width, uint32_t v, unsigned status)
{
    const uint8_t b[] = {v>>24,v>>16,v>>8,v};
    assert(command(ono,5,2,1,b+4-width,width,0) == status);
}

static void empty(void)
{
    port = 99;
    assert(!s16_oca_udp_event(&peer,reply,sizeof reply,&len,&port) && !len && port == 99);
}

static bool card_ready;
static bool send_card(unsigned channel, uint8_t word, uint32_t *finished)
{
    assert(channel == 0 && word == 13);
    *finished = 100;
    return card_ready;
}

static void event(unsigned ono, unsigned width, uint32_t value, unsigned change)
{
    /* AES70.js efcb8343 encodeMessage(Notification(1055,1,1,deadbeef,
     * {EmitterONo:1000,EventID:1e1},2,[0,5,0,1,13,1])). */
    static const uint8_t golden[] = {59,0,4,0,0,0,42,2,0,1,0,0,0,33,0,0,4,31,
        0,1,0,1,2,0,4,222,173,190,239,0,0,3,232,0,1,0,1,0,5,0,1,13,1};
    assert(s16_oca_udp_event(&peer,reply,sizeof reply,&len,&port) && port == 1);
    assert(len == 84+width);
    assert(!memcmp(reply,(uint8_t[]){2,0,0,0,0,1,2,0,0,0,0,16,8,0},14));
    assert(!memcmp(reply+26,(uint8_t[]){192,0,2,16,192,0,2,1,0xfd,0xe8,0xc3,0x50},12));
    assert(sum(reply+14,20)%65535 == 0);
    assert((sum(reply+26,8)+17+len-34+sum(reply+34,(unsigned)len-34))%65535 == 0);
    if (ono == 1000 && value == 13) assert(!memcmp(reply+42,golden,sizeof golden));
    assert(reply[73] == ono>>8 && reply[74] == (uint8_t)ono);
    for (unsigned i = 0; i < width; ++i) assert(reply[len-2-i] == (uint8_t)(value >> (8*i)));
    assert(reply[len-1] == change);
}

int main(void)
{
    s16_oca_reset();
    empty();
    /* Wrong parameter count, truncated context, unsupported delivery,
     * nonempty destination, unknown ONo, root event or unknown event. */
    assert(command(4,3,1,4,args,sizeof args,1) == 6);
    args[17] = 255; assert(subscribe(1000,true) == 6); args[17] = 4;
    args[22] = 2; assert(subscribe(1000,true) == 6); args[22] = 1;
    args[17] = 0; args[18] = 1; put(args+19,4);
    assert(subscribe(1000,true) == 6);
    args[17]=4; args[18]=222; args[19]=173; args[20]=190;
    assert(subscribe(999,true) == 5 && subscribe(100,true) == 8);
    args[7] = 2; assert(subscribe(1000,true) == 8); args[7] = 1;
    assert(subscribe(1000,true) == 0 && subscribe(1032,true) == 0);
    empty();
    set(1000,1,8,0); set(1000,1,13,0); /* bounded latest state */
    args[18] = 0; assert(subscribe(1000,true) == 0); args[18] = 222;
    assert(!s16_oca_udp_event(&peer,reply,84,&len,&port) && !len);
    event(1000,1,13,1); empty(); /* original context, one event */
    set(1000,1,13,0); set(1000,1,31,7); set(1032,1,5,11); empty();
    assert(!s16_oca_service_preamps(99,send_card)); empty();
    card_ready = true;
    assert(s16_oca_service_preamps(100,send_card)); event(1032,1,13,1); empty();
    set(1000,1,14,0); assert(subscribe(1000,false) == 0); empty();
    assert(subscribe(1000,false) == 9);
    assert(subscribe(1032,false) == 0);

    assert(subscribe(S16_OCA_RX_GROUP,true) == 0 && subscribe(S16_OCA_TX_B_PORT,true) == 0);
    set(S16_OCA_RX_GROUP,4,0xef112233,0); event(S16_OCA_RX_GROUP,4,0xef112233,1);
    set(S16_OCA_TX_B_PORT,2,0xf501,0); event(S16_OCA_TX_B_PORT,2,0xf501,1);
    assert(subscribe(S16_OCA_MONITOR_CHANNEL,true) == 0);
    set(S16_OCA_MONITOR_CHANNEL,1,16,0); event(S16_OCA_MONITOR_CHANNEL,1,16,1);
    set(S16_OCA_MONITOR_SOURCE,1,1,0); /* clamp plus changed allowable maximum */
    event(S16_OCA_MONITOR_CHANNEL,1,8,3); event(S16_OCA_MONITOR_CHANNEL,1,8,1); empty();

    assert(subscribe(S16_OCA_MONITOR_CHANNEL,false) == 0);
    assert(subscribe(S16_OCA_RX_GROUP,false) == 0 && subscribe(S16_OCA_TX_B_PORT,false) == 0);
    s16_oca_board_profile(false);
    assert(subscribe(S16_OCA_MONITOR_CHANNEL,true) == 8 && subscribe(S16_OCA_RX_PORT,true) == 8);
    for (unsigned i = 0; i < S16_OCA_SUBSCRIPTIONS; ++i) assert(subscribe(1016+i,true) == 0);
    assert(subscribe(1048,true) == 16); /* full: do not evict a live subscriber */
    for (unsigned i = 0; i < S16_OCA_SUBSCRIPTIONS; ++i) set(1016+i,1,1,0);
    /* Full table is drained fairly. Slot order may rotate. */
    unsigned seen = 0;
    for (unsigned i = 0; i < S16_OCA_SUBSCRIPTIONS; ++i) {
        assert(s16_oca_udp_event(&peer,reply,sizeof reply,&len,&port) && len == 85);
        unsigned ch = (reply[73]*256u + reply[74]) - 1016;
        assert(ch < S16_OCA_SUBSCRIPTIONS && !(seen & (1u<<ch)) && reply[len-2] == 1);
        seen |= 1u<<ch;
    }
    empty(); assert(subscribe(1016,false) == 0 && subscribe(1048,true) == 0);
    s16_oca_poll(200); event(1048,1,1,1); empty();

    /* Default AES70.js EV1 fallback has an empty context and destination. */
    assert(subscribe(1048,false) == 0);
    put(args+2,1000); put(args+16,0); args[18] = 1; put(args+19,0);
    assert(command(4,3,1,5,args,21,0) == 0); set(1000,1,11,0);
    assert(s16_oca_udp_event(&peer,reply,sizeof reply,&len,&port) && port == 1);
    assert(len == 81 && reply[66] == 0 && reply[len-2] == 11);
    empty();
}
