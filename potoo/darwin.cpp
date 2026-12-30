// Potoo hands the engine files it may open, so there are no folders to unlock first. Defining the calls here
// keeps PPSSPP's file picker, and the app around it, out of the library.

#include "Common/File/Path.h"
#include "Core/Util/DarwinFileSystemServices.h"

Path DarwinFileSystemServices::reauthorizeBookmarkByPath(const Path &) {
	return Path();
}

void DarwinFileSystemServices::stopAccessingPath(const Path &) {}
