#pragma once

#include <memory>
#include <string>
#include <vector>

#include "Core/FileSystems/DirectoryFileSystem.h"

// The memory stick of a game that also finds the player's saves of other games, which lie on a stick of their own.
// Nothing is ever written there: a save the game changes is copied to its own stick first.
class PotooOthersStick : public DirectoryFileSystem {
public:
	PotooOthersStick(const Path &own, const Path &others);

	// Takes the place of the stick PPSSPP mounted.
	static void Mount(const Path &own, const Path &others);

	std::vector<PSPFileInfo> GetDirListing(std::string_view path, bool *exists = nullptr) override;
	int OpenFile(std::string filename, FileAccess access, const char *devicename = nullptr) override;
	void CloseFile(u32 handle) override;
	size_t ReadFile(u32 handle, u8 *pointer, s64 size) override;
	size_t ReadFile(u32 handle, u8 *pointer, s64 size, int &usec) override;
	size_t SeekFile(u32 handle, s64 position, FileMove type) override;
	PSPFileInfo GetFileInfo(std::string filename) override;
	PSPFileInfo GetFileInfoByHandle(u32 handle) override;
	bool OwnsHandle(u32 handle) override;
	int Ioctl(u32 handle, u32 cmd, u32 indataPtr, u32 inlen, u32 outdataPtr, u32 outlen, int &usec) override;
	PSPDevType DevType(u32 handle) override;
	bool ComputeRecursiveDirSizeIfFast(const std::string &path, int64_t *size) override;

private:
	std::string OthersSave(std::string_view path);
	bool Take(const std::string &save);

	Path own_;
	Path othersPath_;
	DirectoryFileSystem others_;
};
