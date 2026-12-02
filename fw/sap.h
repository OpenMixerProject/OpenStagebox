/* SAP announcements (RFC 2974) with the AES67 SDP of every active TX stream. */
#pragma once
void sap_init(void);
void sap_poll(void);                /* call from the main loop */
