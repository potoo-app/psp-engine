#include "potoo/others.h"

#include <algorithm>

#include "Common/File/FileUtil.h"
#include "Common/StringUtils.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/System.h"

namespace {

constexpr FileSystemFlags STICK = FileSystemFlags::SIMULATE_FAT32 | FileSystemFlags::CARD;
const std::string SAVES = "/PSP/SAVEDATA";

std::vector<std::string> Parts(std::string_view path) {
	std::vector<std::string> parts;
	std::string part;
	for (char c : std::string(path) + "/") {
		if (c != '/' && c != '\\') {
			part += c;
		} else if (!part.empty()) {
			parts.push_back(std::move(part));
			part.clear();
		}
	}
	return parts;
}

bool InSaves(const std::vector<std::string> &parts) {
	return parts.size() >= 2 && equalsNoCase(parts[0], "PSP") && equalsNoCase(parts[1], "SAVEDATA") &&
		std::none_of(parts.begin(), parts.end(), [](const std::string &part) { return part == "." || part == ".."; });
}

}  // namespace

PotooOthersStick::PotooOthersStick(const Path &own, const Path &others)
	: DirectoryFileSystem(&pspFileSystem, own, STICK), own_(own), othersPath_(others), others_(&pspFileSystem, others, STICK) {}

void PotooOthersStick::Mount(const Path &own, const Path &others) {
	auto stick = std::make_shared<PotooOthersStick>(own, others);
	for (const char *name : {"ms0:", "fatms0:", "fatms:", "pfat0:", "msoem0:"}) {
		pspFileSystem.Mount(name, stick);
	}
}

// The folder of the save a path is in when only another game has it.
std::string PotooOthersStick::OthersSave(std::string_view path) {
	const std::vector<std::string> parts = Parts(path);
	if (parts.size() < 3 || !InSaves(parts)) {
		return "";
	}
	const std::string save = SAVES + "/" + parts[2];
	return !DirectoryFileSystem::GetFileInfo(save).exists && others_.GetFileInfo(save).type == FILETYPE_DIRECTORY ? save : "";
}

bool PotooOthersStick::Take(const std::string &save) {
	const std::vector<PSPFileInfo> files = others_.GetDirListing(save);
	if (!DirectoryFileSystem::MkDir(save)) {
		return false;
	}
	for (const PSPFileInfo &file : files) {
		if (file.type == FILETYPE_NORMAL && !File::Copy(othersPath_ / (save.substr(1) + "/" + file.name), own_ / (save.substr(1) + "/" + file.name))) {
			return false;
		}
	}
	return true;
}

std::vector<PSPFileInfo> PotooOthersStick::GetDirListing(std::string_view path, bool *exists) {
	if (!OthersSave(path).empty()) {
		return others_.GetDirListing(path, exists);
	}
	bool here = false;
	std::vector<PSPFileInfo> listing = DirectoryFileSystem::GetDirListing(path, &here);
	const std::vector<std::string> parts = Parts(path);
	if (here && parts.size() == 2 && InSaves(parts)) {
		for (PSPFileInfo &save : others_.GetDirListing(path)) {
			const bool known = std::any_of(listing.begin(), listing.end(), [&](const PSPFileInfo &own) { return equalsNoCase(own.name, save.name); });
			if (!known && save.type == FILETYPE_DIRECTORY) {
				listing.push_back(std::move(save));
			}
		}
	}
	if (exists) {
		*exists = here;
	}
	return listing;
}

int PotooOthersStick::OpenFile(std::string filename, FileAccess access, const char *devicename) {
	const std::string save = OthersSave(filename);
	if (!save.empty()) {
		if (!(access & (FILEACCESS_WRITE | FILEACCESS_APPEND | FILEACCESS_CREATE | FILEACCESS_TRUNCATE))) {
			return others_.OpenFile(filename, access, devicename);
		}
		if (!Take(save)) {
			return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
		}
	}
	return DirectoryFileSystem::OpenFile(filename, access, devicename);
}

PSPFileInfo PotooOthersStick::GetFileInfo(std::string filename) {
	return OthersSave(filename).empty() ? DirectoryFileSystem::GetFileInfo(filename) : others_.GetFileInfo(filename);
}

bool PotooOthersStick::ComputeRecursiveDirSizeIfFast(const std::string &path, int64_t *size) {
	return OthersSave(path).empty() ? DirectoryFileSystem::ComputeRecursiveDirSizeIfFast(path, size) : others_.ComputeRecursiveDirSizeIfFast(path, size);
}

bool PotooOthersStick::OwnsHandle(u32 handle) {
	return DirectoryFileSystem::OwnsHandle(handle) || others_.OwnsHandle(handle);
}

void PotooOthersStick::CloseFile(u32 handle) {
	others_.OwnsHandle(handle) ? others_.CloseFile(handle) : DirectoryFileSystem::CloseFile(handle);
}

size_t PotooOthersStick::ReadFile(u32 handle, u8 *pointer, s64 size) {
	return others_.OwnsHandle(handle) ? others_.ReadFile(handle, pointer, size) : DirectoryFileSystem::ReadFile(handle, pointer, size);
}

size_t PotooOthersStick::ReadFile(u32 handle, u8 *pointer, s64 size, int &usec) {
	return others_.OwnsHandle(handle) ? others_.ReadFile(handle, pointer, size, usec) : DirectoryFileSystem::ReadFile(handle, pointer, size, usec);
}

size_t PotooOthersStick::SeekFile(u32 handle, s64 position, FileMove type) {
	return others_.OwnsHandle(handle) ? others_.SeekFile(handle, position, type) : DirectoryFileSystem::SeekFile(handle, position, type);
}

PSPFileInfo PotooOthersStick::GetFileInfoByHandle(u32 handle) {
	return others_.OwnsHandle(handle) ? others_.GetFileInfoByHandle(handle) : DirectoryFileSystem::GetFileInfoByHandle(handle);
}

int PotooOthersStick::Ioctl(u32 handle, u32 cmd, u32 indataPtr, u32 inlen, u32 outdataPtr, u32 outlen, int &usec) {
	return others_.OwnsHandle(handle) ? others_.Ioctl(handle, cmd, indataPtr, inlen, outdataPtr, outlen, usec) : DirectoryFileSystem::Ioctl(handle, cmd, indataPtr, inlen, outdataPtr, outlen, usec);
}

PSPDevType PotooOthersStick::DevType(u32 handle) {
	return others_.OwnsHandle(handle) ? others_.DevType(handle) : DirectoryFileSystem::DevType(handle);
}
