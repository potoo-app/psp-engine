#pragma once

#include <string>

// Reads what the player may change while a game runs: the settings file, and the game's cheats on the
// memory stick. Reads a file again only when it was written. Call it on the engine's thread, once before the
// game boots and between frames after that.
class PotooFollower {
public:
	explicit PotooFollower(const std::string &settings) : settings_(settings) {}

	void Look();

private:
	// What tells one writing of a file from the next. Empty when there is no file.
	using Stamp = std::string;

	std::string settings_;
	Stamp settingsStamp_;
	Stamp cheatsStamp_;
};
