#pragma once

#include <cstdint>

#include "potoo/lan.h"

// The engine's side of the room's network. PotooLanStart comes before the game, PotooLanStop after it.
void PotooLanStart(const PotooLan *lan);
void PotooLanStop();
void PotooLanDatagram(uint32_t from, uint16_t fromPort, uint16_t toPort, const void *data, int32_t length);
// Someone in the room connects to the game. The stream's number, or 0 when nothing listens there.
uint32_t PotooLanAccept(uint32_t from, uint16_t fromPort, uint16_t toPort);
// False once the engine has ended the stream.
bool PotooLanReceive(uint32_t stream, const void *data, int32_t length);
void PotooLanClosed(uint32_t stream);
