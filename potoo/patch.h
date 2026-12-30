#pragma once

#include <functional>
#include <string>

#include "Common/File/Path.h"

enum class PotooPatchResult {
	DONE,
	STOPPED,
	WRONG_DISC,  // The patch was made for another disc, or another version of it.
	UNKNOWN,     // Not a patch, a damaged one, or one of a kind that can't be read.
	DISC_UNREADABLE,
	NOT_WRITTEN,
};

// Writes the disc a patch (PPF, or VCDIFF as xdelta makes it) turns a disc into. The disc may be compressed; what is
// written is an ISO, which shares what is the same with an uncompressed disc where the file system can do that.
PotooPatchResult PotooPatchDisc(const Path &disc, const Path &patch, const Path &target, const std::function<bool()> &goesOn);

// The same, unless the target is there from an earlier time and neither the disc nor the patch changed since.
PotooPatchResult PotooPatchedDisc(const Path &disc, const Path &patch, const Path &target, const std::function<bool()> &goesOn);
