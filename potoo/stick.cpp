#include "potoo/stick.h"

#include <algorithm>
#include <cstdio>

#include "ext/libzip/zip.h"

#include "Common/File/FileUtil.h"
#include "Core/Util/PathUtil.h"

namespace {

constexpr int64_t MOST_FILES = 20000;
constexpr uint64_t MOST_BYTES = 4ULL << 30;

bool IsDiscID(const std::string &name) {
	return name.size() == 9 && std::all_of(name.begin(), name.begin() + 4, [](char c) { return c >= 'A' && c <= 'Z'; }) &&
		std::all_of(name.begin() + 4, name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::vector<std::string> Split(const std::string &path) {
	std::vector<std::string> parts;
	for (size_t at = 0; at <= path.size();) {
		const size_t end = std::min(path.find('/', at), path.size());
		parts.push_back(path.substr(at, end - at));
		at = end + 1;
	}
	return parts;
}

}  // namespace

StickFolder::StickFolder(const Path &path) : zip_(path) {
	const int64_t count = zip_ ? zip_get_num_entries(zip_, 0) : 0;
	uint64_t bytes = 0;
	for (int64_t i = 0; i < count && count <= MOST_FILES; i++) {
		zip_stat_t about;
		const char *name = zip_get_name(zip_, i, 0);
		if (!name || zip_stat_index(zip_, i, 0, &about) != 0 || !(about.valid & ZIP_STAT_SIZE)) {
			continue;
		}
		std::vector<std::string> parts = Split(name);
		// Computers add files of their own (".DS_Store", "__MACOSX/PSP/...").
		if (!std::all_of(parts.begin(), parts.end(), IsSafePathComponent) || parts[0] == "__MACOSX" || parts.back()[0] == '.') {
			continue;
		}
		const auto found = std::find_if(parts.begin(), parts.end(), IsDiscID);
		if (parts.end() - found < 2) {
			continue;
		}
		const std::string id = *found;
		parts.erase(parts.begin(), found + 1);
		if (discID_.empty()) {
			discID_ = id;
		}
		if (discID_ != id || about.size > MOST_BYTES - bytes) {
			files_.clear();
			return;
		}
		bytes += about.size;
		// The game itself is a file of its own to Potoo.
		if (parts.size() == 1 && parts[0] == "EBOOT.PBP") {
			continue;
		}
		files_.push_back({i, about.size, std::move(parts)});
	}
}

bool StickFolder::Has(const std::string &name) const {
	return std::any_of(files_.begin(), files_.end(), [&](const Entry &file) { return file.path.size() == 1 && file.path[0] == name; });
}

std::vector<uint8_t> StickFolder::Read(const std::string &name, uint64_t most) {
	std::vector<uint8_t> data;
	const auto file = std::find_if(files_.begin(), files_.end(), [&](const Entry &file) { return file.path.back() == name; });
	if (file == files_.end() || file->size == 0 || file->size > most) {
		return data;
	}
	if (zip_file_t *source = zip_fopen_index(zip_, file->index, 0)) {
		data.resize((size_t)file->size);
		const zip_int64_t length = zip_fread(source, data.data(), data.size());
		data.resize(length > 0 ? (size_t)length : 0);
		zip_fclose(source);
	}
	return data;
}

std::string StickFolder::FirstName() const {
	const auto first = std::min_element(files_.begin(), files_.end(), [](const Entry &a, const Entry &b) { return a.path < b.path; });
	return first == files_.end() ? "" : first->path[0];
}

bool StickFolder::WriteTo(const Path &folder) {
	std::vector<char> buffer(256 * 1024);
	for (const Entry &file : files_) {
		Path to = folder;
		for (size_t i = 0; i + 1 < file.path.size(); i++) {
			to /= file.path[i];
		}
		if (!File::CreateFullPath(to)) {
			return false;
		}
		zip_file_t *source = zip_fopen_index(zip_, file.index, 0);
		FILE *target = source ? File::OpenCFile(to / file.path.back(), "wb") : nullptr;
		uint64_t left = file.size;
		while (target && left > 0) {
			const zip_int64_t length = zip_fread(source, buffer.data(), std::min<uint64_t>(left, buffer.size()));
			if (length <= 0 || fwrite(buffer.data(), 1, (size_t)length, target) != (size_t)length) {
				break;
			}
			left -= length;
		}
		if (source) {
			zip_fclose(source);
		}
		if (!target || fclose(target) != 0 || left > 0) {
			return false;
		}
	}
	return IsValid();
}
