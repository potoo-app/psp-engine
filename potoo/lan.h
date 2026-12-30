#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The room's network, as the engine reaches it. Addresses and ports are in host byte order. The calls
// come from any thread, in order and one at a time, may call back into the engine and must not wait. The last
// can come until potoo_engine_end returns.
typedef struct PotooLan {
	void *context;
	void (*datagram)(void *context, uint16_t fromPort, uint32_t to, uint16_t toPort, const void *data, int32_t length);
	// Opens a stream the engine has numbered. Data may follow at once. If nobody answers, the host says
	// so with potoo_engine_lan_closed.
	void (*open)(void *context, uint32_t stream, uint16_t fromPort, uint32_t to, uint16_t toPort);
	void (*send)(void *context, uint32_t stream, const void *data, int32_t length);
	// Ends a stream both ways, after what was already sent.
	void (*close)(void *context, uint32_t stream);
} PotooLan;

#ifdef __cplusplus
}
#endif
