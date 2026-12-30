#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Common/File/Path.h"
#include "Common/File/VFS/ZipFileReader.h"

// A game's folder off a memory stick (PSP/GAME/ULUS10041), zipped. It holds what was added to the game there:
// an update, add-ons or both. Only what is safe to write out again is in here.
class StickFolder {
public:
	explicit StickFolder(const Path &zip);

	bool IsValid() const { return !files_.empty(); }
	const std::string &DiscID() const { return discID_; }
	bool IsUpdate() const { return Has("PBOOT.PBP"); }
	// The first file with that name, in any of its folders. Empty when it isn't there or larger than most.
	std::vector<uint8_t> Read(const std::string &name, uint64_t most);
	// What to call it when no file in it says.
	std::string FirstName() const;
	bool WriteTo(const Path &folder);

private:
	struct Entry {
		int64_t index;
		uint64_t size;
		std::vector<std::string> path;
	};

	bool Has(const std::string &name) const;

	ZipContainer zip_;
	std::string discID_;
	std::vector<Entry> files_;
};
