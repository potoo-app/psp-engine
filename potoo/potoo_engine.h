#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lan.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POTOO_ENGINE_API 1
#define POTOO_EXPORT __attribute__((visibility("default")))

typedef enum {
	POTOO_EVENT_STARTED = 1,      // The game is booted. text: its id.
	POTOO_EVENT_FRAME = 2,        // A frame was shown. value: how many so far.
	POTOO_EVENT_OUTPUT = 3,       // The program printed something. text: what.
	POTOO_EVENT_FAILED = 4,       // The game could not start, or crashed. text: why.
	POTOO_EVENT_ENDED = 5,        // Everything is stopped and freed. Always the last event.
	POTOO_EVENT_QUIT = 6,         // The game quit by itself. potoo_engine_end is still to be called.
} PotooEvent;

// Called from the engine's own thread, except ENDED, which comes from the caller of potoo_engine_end.
typedef void (*PotooEventCallback)(void *context, int32_t event, int64_t value, const char *text);

// The version of this interface the engine was built with.
POTOO_EXPORT int32_t potoo_engine_api(void);

// Starts a game. config is a JSON object:
//   game, assets, memory, data: paths. layer: use the Metal layer given to potoo_engine_set_layer.
//   jit: whether code may be generated. mac: the console's network address, name: its player's name.
//   language: the player's, as "de" or "zh-Hant-TW", for games that ask the console.
//   settings: a JSON file of what the player may change, followed while the game runs. Each is optional:
//     scale: how many times the console's 480x272 it draws at, 0 for what the layer needs.
//     filtering: auto, nearest, linear or best. frameSkip: frames left out for each one drawn, -1 as needed.
//     speed: in percent. confirm: cross or circle, as games ask the console when they start.
//     Without the file, or once it is gone, everything is as usual.
//   The game's cheats, PSP/Cheats/<id>.ini on the memory stick, are followed too. Without the file cheats are off.
//   groupServer: the address in the room that answers for the ad hoc server, "10.0.0.1". With it and a network
//     the console's WLAN is on, and the game runs at 100% without cheats, as the others in the room do.
//   others: a second memory stick with the player's saves of other games, which this one finds beside its own.
//     It is only read.
//   patch: a PPF or xdelta patch for the disc, patched: the ISO the engine writes for it and plays, ending in .iso.
//     It is made when the game starts, and again only when the disc or the patch changed.
//   offscreen: draw without a layer, picture: where to save the last picture when the game ends. For tests.
// One game at a time. After ENDED the same loaded copy can start another.
POTOO_EXPORT bool potoo_engine_start(const char *config, PotooEventCallback callback, void *context);

// The CAMetalLayer to draw into, before start.
POTOO_EXPORT void potoo_engine_set_layer(void *layer);

// The layer's size in pixels, before start and whenever it changes. The layer has its new bounds by then.
POTOO_EXPORT void potoo_engine_resize(int32_t width, int32_t height);

// Buttons held now, as the PSP numbers them, and the stick from -1 to 1.
POTOO_EXPORT void potoo_engine_input(uint32_t buttons, float x, float y);

// Fills interleaved 16-bit stereo at the given rate. Returns the frames that were real sound.
POTOO_EXPORT int32_t potoo_engine_audio(int16_t *out, int32_t frames, int32_t rate);

POTOO_EXPORT void potoo_engine_pause(bool paused);

// The game's picture as a CVPixelBuffer in BGRA, at the device's uptime in nanoseconds. It is valid during the call, or
// for as long as it is retained. Called from a thread of the system's that must not be kept waiting.
typedef void (*PotooPictureCallback)(void *context, void *buffer, uint64_t time);

// Hands the picture over as well, for others to watch: up to rate times a second, with side pixels on its shorter side
// or fewer. It takes the place of the callback before, which is never called again once this returns. side 0 ends it.
// False where the engine draws without Metal.
POTOO_EXPORT bool potoo_engine_share(int32_t side, int32_t rate, PotooPictureCallback picture, void *context);

// The room's network, before start. Without it the console's WLAN switch is off. The engine has no other
// way to reach a network.
POTOO_EXPORT void potoo_engine_lan(const PotooLan *lan);

// What arrives from the room. from is the sender's address as the room knows it.
POTOO_EXPORT void potoo_engine_lan_datagram(uint32_t from, uint16_t from_port, uint16_t to_port, const void *data, int32_t length);
// Someone connects to the game. Returns the new stream's number, or 0 when nothing listens there.
POTOO_EXPORT uint32_t potoo_engine_lan_accept(uint32_t from, uint16_t from_port, uint16_t to_port);
// Bytes on a stream. False once the engine has ended it.
POTOO_EXPORT bool potoo_engine_lan_receive(uint32_t stream, const void *data, int32_t length);
POTOO_EXPORT void potoo_engine_lan_closed(uint32_t stream);
// The room is gone. Everything the game does on the network fails from now on.
POTOO_EXPORT void potoo_engine_lan_stop(void);

// Says what a file is, as a JSON object, without starting it. Call it while no game runs.
//   kind: disc, package (a PBP), program (a bare executable), update or addon (a PKG for a game, or a zip of its folder off a memory stick), ps1, video or unknown.
//   DISC_ID, TITLE, CATEGORY, DISC_VERSION, APP_VER: as the game's PARAM.SFO has them, where it does.
//   packed: a whole game inside a PKG, of which everything else here is said. potoo_engine_unpack takes it out as EBOOT.PBP.
//   titles: its names by the console's language number. icon, picture: whether it brings these.
// The pictures are written to the folder art as icon.png and picture.png, when art isn't null. Returns the
// length of the text, which is in out if that is less than size. icon and picture are false when the
// file could not be written.
POTOO_EXPORT int32_t potoo_engine_read(const char *file, const char *art, char *out, int32_t size);

// Writes the files an update, add-on or packed game puts into its folder on the memory stick. Returns 0 when all are there.
POTOO_EXPORT int32_t potoo_engine_unpack(const char *file, const char *folder);

// The regional versions of games that can play together, as a JSON object: the disc id of one and the id it meets
// the others under. Returns the length of the text like potoo_engine_read.
POTOO_EXPORT int32_t potoo_engine_pairs(char *out, int32_t size);

// Stops the game, joins every thread and frees everything, then sends ENDED.
POTOO_EXPORT void potoo_engine_end(void);

#ifdef __cplusplus
}
#endif
