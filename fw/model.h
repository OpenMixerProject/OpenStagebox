/* What differs between the boxes at compile time: the channel layout of the
 * bitstream and the size of the tables. S32 and DL32 share one binary (the
 * name comes from the image header, see dev.c); the S16 gets its own
 * (-DMODEL_S16: other board, 20 KB of RAM). */
#pragma once

#ifdef MODEL_S16
/* OpenAudioFPGA s16_spartan, one AES50 port and AES67 (consoles/s16):
 * line 0 / 1 inputs 1-16 and line outputs 1-8 / daughter connector,
 * line 2 headphones, lines 3-8 AES50, lines 9-12 AES67 */
#define MODEL_FALLBACK  "S16"
#define PLATFORM_ID     3u              /* core_info bits 31..24 */
#define BITSTREAM       "s16_spartan"
#define LINES           13              /* TDM lines of 8 channels per direction */
#define INPUTS          16
#define SRC_AD          0               /* sources  0..15: A/D 1..16        */
#define SRC_AES50       24              /*         24..71: AES50 RX 1..48   */
#define SRC_NET         72              /*        72..103: AES67 RX 1..32   */
#define DST_DA          0               /* destinations 0..7: D/A 1..8, 8..15 daughter connector */
#define DST_HP          16              /*         16, 17: headphones L, R  */
#define DST_AES50       24              /*         24..71: AES50 TX 1..48   */
#define DST_NET         72              /*        72..103: AES67 TX 1..32   */
#define AD_REVERSED     0               /* slot order on the TDM lines not measured yet */
#define PREAMP_GAIN_STEPS 20
#define TX_SLOTS        2
#define MODEL_DESCRIPTION "Stage box with OpenAudioFPGA: 16 in, 8 out, AES50, AES67"
#define RX_SLOTS        4
#else
/* OpenAudioFPGA dls32_lattice */
#define MODEL_FALLBACK  "S32"
#define PLATFORM_ID     4u
#define BITSTREAM       "dls32_lattice"
#define LINES           8
#define INPUTS          32
#define SRC_AD          0               /* sources  0..31: A/D 1..32        */
#define SRC_NET         32              /*         32..63: AES67 RX 1..32   */
#define DST_DA          0               /* destinations 0..15: D/A 1..16    */
#define DST_P16         16              /*         16..31: UltraNet A, B    */
#define DST_NET         32              /*         32..63: AES67 TX 1..32   */
#define AD_REVERSED     1               /* converters send their 8 channels backwards */
#define PREAMP_GAIN_STEPS 20
#define TX_SLOTS        4
#define MODEL_DESCRIPTION "Stage box with OpenAudioFPGA: 32 in, 16 out, UltraNet, AES67"
#define RX_SLOTS        8
#endif

#define CHANNELS        (LINES * 8)
