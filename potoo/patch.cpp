#include "potoo/patch.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#ifdef __APPLE__
#include <sys/clonefile.h>
#endif
#include <unistd.h>

#include "Common/File/FileUtil.h"
#include "Core/FileSystems/BlockDevices.h"
#include "Core/Loaders.h"
#include "ext/lzma-sdk/Lzma2Dec.h"

namespace {

constexpr u64 PIECE = 1 << 20;
constexpr size_t PIECES = 32;
constexpr u64 SAME = 64 << 10;  // What is compared at once, and left alone when it is the same.
constexpr u64 LARGEST_DISC = 4ull << 30;
constexpr u64 LARGEST_WINDOW = 256 << 20;

struct Failed {
	PotooPatchResult how;
};

void Need(bool good, PotooPatchResult how = PotooPatchResult::UNKNOWN) {
	if (!good) {
		throw Failed{how};
	}
}

class Disc {
public:
	explicit Disc(const Path &path) : loader_(ConstructFileLoader(path)) {
		std::string error;
		if (loader_ && loader_->Exists()) {
			device_.reset(ConstructBlockDevice(loader_.get(), &error));
		}
		Need(device_ && device_->IsOK(), PotooPatchResult::DISC_UNREADABLE);
		size = device_->GetUncompressedSize();
		isPlain = size == (u64)loader_->FileSize();
	}

	void Read(u64 at, u8 *to, u64 count) {
		Need(at <= size && count <= size - at, PotooPatchResult::WRONG_DISC);
		while (count) {
			const std::vector<u8> &piece = Piece(at / PIECE);
			const u64 from = at % PIECE, length = std::min<u64>(count, PIECE - from);
			memcpy(to, piece.data() + from, length);
			at += length;
			to += length;
			count -= length;
		}
	}

	u64 size;
	bool isPlain;

private:
	const std::vector<u8> &Piece(u64 number) {
		auto found = pieces_.find(number);
		if (found == pieces_.end()) {
			if (pieces_.size() >= PIECES) {
				pieces_.erase(std::min_element(pieces_.begin(), pieces_.end(), [](const auto &a, const auto &b) { return a.second.used < b.second.used; }));
			}
			std::vector<u8> data(PIECE);
			const u64 at = number * PIECE, length = std::min(PIECE, size - at);
			if (isPlain) {
				Need(loader_->ReadAt(at, 1, length, data.data()) == length, PotooPatchResult::DISC_UNREADABLE);
			} else {
				const int blocks = (int)((length + device_->GetBlockSize() - 1) / device_->GetBlockSize());
				Need(device_->ReadBlocks((u32)(at / device_->GetBlockSize()), blocks, data.data()), PotooPatchResult::DISC_UNREADABLE);
			}
			found = pieces_.emplace(number, Kept{std::move(data), 0}).first;
		}
		found->second.used = ++uses_;
		return found->second.data;
	}

	struct Kept {
		std::vector<u8> data;
		u64 used;
	};

	std::unique_ptr<FileLoader> loader_;
	std::unique_ptr<BlockDevice> device_;
	std::map<u64, Kept> pieces_;
	u64 uses_ = 0;
};

class Target {
public:
	Target(const Path &path, const Path &disc, bool isPlain) {
		File::Delete(path);
#ifdef __APPLE__
		clones = isPlain && clonefile(disc.c_str(), path.c_str(), 0) == 0;
#endif
		file_ = File::OpenCFile(path, clones ? "r+b" : "w+b");
		Need(file_ != nullptr, PotooPatchResult::NOT_WRITTEN);
	}

	~Target() {
		if (file_) {
			fclose(file_);
		}
	}

	void Write(u64 at, const u8 *data, u64 count) {
		std::vector<u8> there(SAME);
		while (count) {
			const u64 length = std::min(count, SAME - at % SAME);
			const bool same = clones && pread(fileno(file_), there.data(), length, at) == (ssize_t)length && !memcmp(there.data(), data, length);
			Need(same || pwrite(fileno(file_), data, length, at) == (ssize_t)length, PotooPatchResult::NOT_WRITTEN);
			at += length;
			data += length;
			count -= length;
		}
	}

	void End(u64 size) {
		const bool ended = ftruncate(fileno(file_), size) == 0;
		const bool closed = fclose(file_) == 0;
		file_ = nullptr;
		Need(ended && closed, PotooPatchResult::NOT_WRITTEN);
	}

	bool clones = false;

private:
	FILE *file_;
};

class Patch {
public:
	explicit Patch(const Path &path) : file_(File::OpenCFile(path, "rb")) {
		Need(file_ != nullptr);
		size = File::GetFileSize(file_);
	}

	~Patch() { fclose(file_); }

	u64 Left() const { return size - at_; }
	void Seek(u64 at) {
		Need(at <= size);
		at_ = at;
		fseeko(file_, at, SEEK_SET);
	}
	void Read(void *to, u64 count) {
		Need(count <= Left() && fread(to, 1, count, file_) == count);
		at_ += count;
	}
	u8 Byte() {
		u8 byte;
		Read(&byte, 1);
		return byte;
	}
	u64 Number() {
		u64 number = 0;
		for (int i = 0; i < 9; i++) {
			const u8 byte = Byte();
			number = number << 7 | (byte & 0x7F);
			if (!(byte & 0x80)) {
				return number;
			}
		}
		throw Failed{PotooPatchResult::UNKNOWN};
	}

	u64 size;

private:
	FILE *file_ = nullptr;
	u64 at_ = 0;
};

// Integers in a PPF are little-endian, as on everything this runs on.
void ApplyPPF(Patch &patch, Disc &disc, Target &target, const std::function<bool()> &goesOn) {
	u8 head[60];
	patch.Read(head, 6);
	const int version = head[3] - '0';
	Need(version >= 1 && version <= 3 && head[5] == version - 1);
	u64 start = 56, end = patch.size;
	bool undo = false;
	u64 check = 0;
	if (version == 2) {
		start = 1084;
		check = 0x9320;
	} else if (version == 3) {
		patch.Seek(56);
		patch.Read(head, 4);
		check = !head[1] ? 0 : head[0] ? 0x80A0 : 0x9320;
		undo = head[2] != 0;
		start = check ? 1084 : 60;
	}
	if (check) {
		u8 wanted[1024], there[1024];
		patch.Seek(60);
		patch.Read(wanted, sizeof(wanted));
		disc.Read(check, there, sizeof(there));
		Need(!memcmp(wanted, there, sizeof(there)), PotooPatchResult::WRONG_DISC);
	}
	// A text about the patch may follow the changes, with its length in 4 bytes, or 2 in version 3.
	const u64 counted = version == 3 ? 2 : 4;
	if (version >= 2 && patch.size >= start + 38) {
		char mark[4];
		u32 length = 0;
		patch.Seek(patch.size - counted - 4);
		patch.Read(mark, 4);
		patch.Read(&length, counted);
		const u64 text = (u64)length + 18 + 16 + counted;
		if (!memcmp(mark, ".DIZ", 4) && text <= patch.size - start) {
			end -= text;
		}
	}

	if (!target.clones) {
		std::vector<u8> data(PIECE);
		for (u64 at = 0; at < disc.size; at += PIECE) {
			Need(goesOn(), PotooPatchResult::STOPPED);
			const u64 length = std::min(PIECE, disc.size - at);
			disc.Read(at, data.data(), length);
			target.Write(at, data.data(), length);
		}
	}
	u64 size = disc.size;
	patch.Seek(start);
	while (patch.size - patch.Left() < end) {
		u64 at = 0;
		u8 data[255];
		patch.Read(&at, version == 3 ? 8 : 4);
		const u8 count = patch.Byte();
		patch.Read(data, count);
		if (undo) {
			u8 before[255];
			patch.Read(before, count);
		}
		Need(at < LARGEST_DISC);
		target.Write(at, data, count);
		size = std::max(size, at + count);
	}
	target.End(size);
}

// xdelta packs all sections of one kind as a single xz stream, which goes on from window to window.
class Unpacker {
public:
	Unpacker() { Lzma2Dec_CONSTRUCT(&decoder_); }
	~Unpacker() { Lzma2Dec_Free(&decoder_, &ALLOCATOR); }

	std::vector<u8> Unpack(const std::vector<u8> &packed, u64 size) {
		size_t at = 0;
		if (!begun_) {
			constexpr size_t STREAM = 12;
			Need(packed.size() > STREAM + 8 && !memcmp(packed.data(), "\xFD" "7zXZ", 6));
			const u8 *block = packed.data() + STREAM;
			at = STREAM + (block[0] + 1) * 4;
			Need(block[0] && at <= packed.size() && block[1] == 0 && block[2] == 0x21 && block[3] == 1);
			Need(Lzma2Dec_Allocate(&decoder_, block[4], &ALLOCATOR) == SZ_OK);
			Lzma2Dec_Init(&decoder_);
			begun_ = true;
		}
		std::vector<u8> data(size + 1);  // One too many shows a stream that goes on.
		size_t made = 0;
		while (at < packed.size()) {
			SizeT out = data.size() - made, in = packed.size() - at;
			ELzmaStatus status;
			Need(Lzma2Dec_DecodeToBuf(&decoder_, data.data() + made, &out, packed.data() + at, &in, LZMA_FINISH_ANY, &status) == SZ_OK && (in || out));
			made += out;
			at += in;
		}
		Need(made == size);
		data.pop_back();
		return data;
	}

private:
	static constexpr ISzAlloc ALLOCATOR = {[](ISzAllocPtr, size_t size) { return malloc(size); }, [](ISzAllocPtr, void *data) { free(data); }};

	CLzma2Dec decoder_;
	bool begun_ = false;
};

struct Section {
	std::vector<u8> data;
	size_t at = 0;

	u8 Byte() {
		Need(at < data.size());
		return data[at++];
	}
	u64 Number() {
		u64 number = 0;
		for (int i = 0; i < 9; i++) {
			const u8 byte = Byte();
			number = number << 7 | (byte & 0x7F);
			if (!(byte & 0x80)) {
				return number;
			}
		}
		throw Failed{PotooPatchResult::UNKNOWN};
	}
};

struct Instruction {
	enum { NONE, ADD, RUN, COPY } kind = NONE;
	u8 size = 0;
	u8 mode = 0;
};

// The default code table of RFC 3284, 5.6.
std::vector<std::array<Instruction, 2>> CodeTable() {
	std::vector<std::array<Instruction, 2>> table;
	const auto add = [&](Instruction first, Instruction second = {}) { table.push_back({first, second}); };
	add({Instruction::RUN});
	for (u8 size = 0; size <= 17; size++) {
		add({Instruction::ADD, size});
	}
	for (u8 mode = 0; mode < 9; mode++) {
		add({Instruction::COPY, 0, mode});
		for (u8 size = 4; size <= 18; size++) {
			add({Instruction::COPY, size, mode});
		}
	}
	for (u8 mode = 0; mode < 9; mode++) {
		for (u8 added = 1; added <= 4; added++) {
			for (u8 size = 4; size <= (mode < 6 ? 6 : 4); size++) {
				add({Instruction::ADD, added}, {Instruction::COPY, size, mode});
			}
		}
	}
	for (u8 mode = 0; mode < 9; mode++) {
		add({Instruction::COPY, 4, mode}, {Instruction::ADD, 1});
	}
	return table;
}

u32 Adler32(const std::vector<u8> &data) {
	u32 a = 1, b = 0;
	for (size_t i = 0; i < data.size();) {
		for (const size_t end = std::min(data.size(), i + 5552); i < end; i++) {
			b += a += data[i];
		}
		a %= 65521;
		b %= 65521;
	}
	return b << 16 | a;
}

class Addresses {
public:
	u64 Next(u8 mode, u64 here, Section &section) {
		u64 address;
		if (mode == 0) {
			address = section.Number();
		} else if (mode == 1) {
			address = here - section.Number();
		} else if (mode < 6) {
			address = near_[mode - 2] + section.Number();
		} else {
			address = same_[(mode - 6) * 256 + section.Byte()];
		}
		Need(address < here);
		near_[next_] = address;
		next_ = (next_ + 1) % 4;
		same_[address % (3 * 256)] = address;
		return address;
	}

private:
	u64 near_[4]{};
	u64 same_[3 * 256]{};
	int next_ = 0;
};

void ApplyVCDIFF(Patch &patch, Disc &disc, Target &target, const std::function<bool()> &goesOn) {
	enum { SECONDARY = 1, OWN_TABLE = 2, ABOUT = 4 };
	enum { FROM_DISC = 1, FROM_TARGET = 2, CHECKED = 4 };
	constexpr u8 LZMA = 2;
	patch.Seek(4);
	const u8 head = patch.Byte();
	Need(!(head & OWN_TABLE));
	Need(!(head & SECONDARY) || patch.Byte() == LZMA);
	if (head & ABOUT) {
		const u64 length = patch.Number();
		Need(length <= patch.Left());
		patch.Seek(patch.size - patch.Left() + length);
	}

	const std::vector<std::array<Instruction, 2>> table = CodeTable();
	Unpacker unpackers[3];
	u64 written = 0;
	while (patch.Left()) {
		Need(goesOn(), PotooPatchResult::STOPPED);
		const u8 kind = patch.Byte();
		Need(!(kind & FROM_TARGET));
		u64 sourceSize = 0, source = 0;
		if (kind & FROM_DISC) {
			sourceSize = patch.Number();
			source = patch.Number();
		}
		patch.Number();
		const u64 size = patch.Number();
		const u8 packed = patch.Byte();
		u64 lengths[3];
		for (u64 &length : lengths) {
			length = patch.Number();
		}
		Need(size <= LARGEST_WINDOW && written + size <= LARGEST_DISC && sourceSize <= LARGEST_DISC && source <= LARGEST_DISC);
		u32 checksum = 0;
		if (kind & CHECKED) {
			for (int i = 0; i < 4; i++) {
				checksum = checksum << 8 | patch.Byte();
			}
		}
		Section sections[3];
		for (int i = 0; i < 3; i++) {
			Need(lengths[i] <= patch.Left());
			sections[i].data.resize(lengths[i]);
			patch.Read(sections[i].data.data(), lengths[i]);
			if (packed >> i & 1) {
				const u64 whole = sections[i].Number();
				Need(whole <= LARGEST_WINDOW * 2);
				sections[i].data.erase(sections[i].data.begin(), sections[i].data.begin() + sections[i].at);
				sections[i] = {unpackers[i].Unpack(sections[i].data, whole)};
			}
		}
		Section &added = sections[0], &codes = sections[1], &places = sections[2];

		std::vector<u8> window(size);
		Addresses addresses;
		u64 at = 0;
		while (at < size) {
			for (const Instruction &instruction : table[codes.Byte()]) {
				if (instruction.kind == Instruction::NONE) {
					continue;
				}
				u64 count = instruction.size ? instruction.size : codes.Number();
				Need(count <= size - at);
				if (instruction.kind == Instruction::ADD) {
					Need(count <= added.data.size() - added.at);
					memcpy(window.data() + at, added.data.data() + added.at, count);
					added.at += count;
					at += count;
				} else if (instruction.kind == Instruction::RUN) {
					memset(window.data() + at, added.Byte(), count);
					at += count;
				} else {
					u64 address = addresses.Next(instruction.mode, sourceSize + at, places);
					if (address < sourceSize) {
						const u64 length = std::min(count, sourceSize - address);
						disc.Read(source + address, window.data() + at, length);
						at += length;
						address += length;
						count -= length;
					}
					// A copy may read what it has just written.
					for (; count; count--) {
						window[at++] = window[address++ - sourceSize];
					}
				}
			}
		}
		Need(!(kind & CHECKED) || Adler32(window) == checksum, PotooPatchResult::WRONG_DISC);
		target.Write(written, window.data(), size);
		written += size;
	}
	Need(written > 0);
	target.End(written);
}

}  // namespace

PotooPatchResult PotooPatchDisc(const Path &disc, const Path &patch, const Path &target, const std::function<bool()> &goesOn) {
	try {
		Patch changes(patch);
		char magic[4];
		changes.Read(magic, 4);
		changes.Seek(0);
		const bool isPPF = !memcmp(magic, "PPF", 3);
		Need(isPPF || !memcmp(magic, "\xD6\xC3\xC4\0", 4));
		Disc from(disc);
		Target to(target, disc, from.isPlain);
		(isPPF ? ApplyPPF : ApplyVCDIFF)(changes, from, to, goesOn);
		return PotooPatchResult::DONE;
	} catch (const Failed &failed) {
		File::Delete(target);
		return failed.how;
	}
}

PotooPatchResult PotooPatchedDisc(const Path &disc, const Path &patch, const Path &target, const std::function<bool()> &goesOn) {
	const Path note = target.WithExtraExtension(".from");
	std::string from, noted;
	for (const Path &path : {disc, patch}) {
		File::FileInfo info;
		if (!File::GetFileInfo(path, &info)) {
			return PotooPatchResult::DISC_UNREADABLE;
		}
		from += path.GetFilename() + " " + std::to_string(info.size) + " " + std::to_string(info.mtime) + "\n";
	}
	if (File::Exists(target) && File::ReadTextFileToString(note, &noted) && noted == from) {
		return PotooPatchResult::DONE;
	}
	File::Delete(note);
	if (!File::CreateFullPath(target.NavigateUp())) {
		return PotooPatchResult::NOT_WRITTEN;
	}
	const PotooPatchResult result = PotooPatchDisc(disc, patch, target, goesOn);
	if (result == PotooPatchResult::DONE) {
		File::WriteStringToFile(true, from, note);
	}
	return result;
}
