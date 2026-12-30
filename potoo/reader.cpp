// potoo-reader <file> [folder]: prints what a file is and writes its pictures into the folder.
// potoo-reader --unpack <file> <folder>: writes the files of an update, add-on or packed game into the folder.
// potoo-reader --pairs: prints the regional versions that play together.
#include <cstdio>
#include <cstring>
#include <vector>

#include "potoo_engine.h"

int main(int argc, char **argv) {
	if (argc == 4 && !strcmp(argv[1], "--unpack")) {
		return potoo_engine_unpack(argv[2], argv[3]);
	}
	std::vector<char> text(64 * 1024);
	if (argc == 2 && !strcmp(argv[1], "--pairs")) {
		if (potoo_engine_pairs(text.data(), (int32_t)text.size()) >= (int32_t)text.size()) {
			return 1;
		}
		puts(text.data());
		return 0;
	}
	if (argc < 2 || argc > 3) {
		fprintf(stderr, "potoo-reader <file> [folder for its pictures]\npotoo-reader --unpack <file> <folder>\npotoo-reader --pairs\n");
		return 2;
	}
	if (potoo_engine_read(argv[1], argc > 2 ? argv[2] : nullptr, text.data(), (int32_t)text.size()) >= (int32_t)text.size()) {
		return 1;
	}
	puts(text.data());
	return 0;
}
