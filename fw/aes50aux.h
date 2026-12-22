/* AES50 aux channel: the stage box side of the remote protocol of the X32 /
 * M32 consoles (preamp gain and phantom power from the console, device type
 * and channel names to it). See aes50aux.c. */
#pragma once

void aes50aux_start(void);          /* after every FPGA (re)load */
void aes50aux_poll(void);           /* main loop */
void aes50aux_status(void);         /* console */
