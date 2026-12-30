// potoo-reader <file> [folder]: prints what a file is and writes its pictures into the folder.
// potoo-reader --unpack <file> <folder>: writes the files of an update or add-on into the folder.
#include <cstdio>
#include <cstring>
#include <vector>

#include "potoo_engine.h"

int main(int argc, char **argv) {
	if (argc == 4 && !strcmp(argv[1], "--unpack")) {
		return potoo_engine_unpack(argv[2], argv[3]);
	}
	if (argc < 2 || argc > 3) {
		fprintf(stderr, "potoo-reader <file> [folder for its pictures]\npotoo-reader --unpack <file> <folder>\n");
		return 2;
	}
	std::vector<char> text(64 * 1024);
	if (potoo_engine_read(argv[1], argc > 2 ? argv[2] : nullptr, text.data(), (int32_t)text.size()) >= (int32_t)text.size()) {
		return 1;
	}
	puts(text.data());
	return 0;
}
