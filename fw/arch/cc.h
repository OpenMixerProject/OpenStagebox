/* lwIP compiler/platform glue for the bare-metal GD32F303 build. */
#pragma once
#include <stdint.h>

#define LWIP_NO_CTYPE_H  1
#define LWIP_NO_UNISTD_H 1

uint32_t port_rand(void);
void port_assert(const char *msg);

#define LWIP_RAND()             port_rand()
#define LWIP_PLATFORM_DIAG(x)   do { } while (0)
#define LWIP_PLATFORM_ASSERT(x) port_assert(x)
