#pragma once

#include <cstdint>

#include "potoo/lan.h"

// The room's network over one local socket, for a game that runs in a process of its own. A message is six
// uint32_t of the machine's own byte order, then its data: length of the data, kind, stream, address, fromPort, toPort.
//   1 datagram: address is who it goes to, or came from.
//   2 open: address as above. From the game, stream is the new stream's number. To the game, it is a number to
//     answer with.
//   3 data, 4 close: on a stream.
//   5 answer to an open: stream is the new stream's number or 0 when nothing listens, address the open's number.
struct PotooLanEngine {
	void (*datagram)(uint32_t from, uint16_t fromPort, uint16_t toPort, const void *data, int32_t length);
	uint32_t (*accept)(uint32_t from, uint16_t fromPort, uint16_t toPort);
	bool (*receive)(uint32_t stream, const void *data, int32_t length);
	void (*closed)(uint32_t stream);
	// The other end is gone.
	void (*stop)();
};

// What the engine reaches the room with, once in a process. socket is connected.
PotooLan PotooLanOverSocket(int socket);
// Passes on what arrives, on a thread of its own. Call it once the engine has the network.
void PotooLanListen(const PotooLanEngine &engine);
// Ends both ways once, before the engine ends. What the engine still sends goes nowhere.
void PotooLanLeave();
