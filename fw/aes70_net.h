/* AES70 (OCA) remote control: OCP.1 over TCP, announced with mDNS as _oca._tcp. */
#pragma once
#include <stdint.h>

#define AES70_PORT 65000

void aes70_dev_build(void);         /* aes70_dev.c: the object tree */

void aes70_net_start(void);         /* after ethif_start() */
void aes70_net_poll(void);          /* call from the main loop */
void aes70_net_renamed(void);       /* dev_name changed: mDNS names follow */
int64_t aes70_now(void);            /* milliseconds, does not wrap */
int  aes70_net_sessions(void);
