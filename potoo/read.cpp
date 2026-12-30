// What a file is, for whoever adds it to a library: read without starting a game.
#include <algorithm>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "potoo/potoo_engine.h"
#include "potoo/stick.h"

#include "Common/Data/Encoding/Utf8.h"
#include "Common/Data/Format/JSONWriter.h"
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Core/ELF/PBPReader.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/BlockDevices.h"
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/HLE/proAdhocServer.h"
#include "Core/Loaders.h"
#include "Core/Util/PathUtil.h"
#include "Core/Util/PkgUnpack.h"

extern std::vector<db_crosslink> crosslinks;

namespace {

constexpr s64 LARGEST_PART = 16 * 1024 * 1024;

struct Contents {
	std::vector<u8> about, icon, picture;
};

std::vector<u8> ReadFromDisc(ISOFileSystem &disc, const char *name) {
	std::vector<u8> data;
	const PSPFileInfo info = disc.GetFileInfo(name);
	if (!info.exists || info.size <= 0 || info.size > LARGEST_PART) {
		return data;
	}
	const int handle = disc.OpenFile(name, FILEACCESS_READ);
	if (handle < 0) {
		return data;
	}
	data.resize((size_t)info.size);
	data.resize(disc.ReadFile(handle, data.data(), info.size));
	disc.CloseFile(handle);
	return data;
}

// The PARAM.SFO of a PBP that is in memory whole or by its beginning.
std::vector<u8> AboutPBP(const std::vector<u8> &pbp) {
	u32 offsets[2];  // Of the PARAM.SFO and of what comes after it.
	if (pbp.size() < 16 || memcmp(pbp.data(), "\0PBP", 4)) {
		return {};
	}
	memcpy(offsets, pbp.data() + 8, sizeof(offsets));
	if (offsets[0] > offsets[1] || offsets[1] > pbp.size()) {
		return {};
	}
	return std::vector<u8>(pbp.begin() + offsets[0], pbp.begin() + offsets[1]);
}

std::vector<u8> ReadFromPBP(const PBPReader &pbp, PBPSubFile part) {
	std::vector<u8> data;
	const size_t size = pbp.GetSubFileSize(part);
	if (size > 0 && size <= LARGEST_PART) {
		pbp.GetSubFile(part, &data);
	}
	return data;
}

bool ReadDisc(FileLoader *loader, Contents *contents) {
	std::string error;
	std::shared_ptr<BlockDevice> blocks(ConstructBlockDevice(loader, &error));
	if (!blocks) {
		return false;
	}
	SequentialHandleAllocator handles;
	ISOFileSystem disc(&handles, blocks);
	contents->about = ReadFromDisc(disc, "/PSP_GAME/PARAM.SFO");
	contents->icon = ReadFromDisc(disc, "/PSP_GAME/ICON0.PNG");
	contents->picture = ReadFromDisc(disc, "/PSP_GAME/PIC1.PNG");
	return true;
}

bool ReadPBP(FileLoader *loader, Contents *contents) {
	const PBPReader pbp(loader);
	if (!pbp.IsValid()) {
		return false;
	}
	contents->about = ReadFromPBP(pbp, PBP_PARAM_SFO);
	contents->icon = ReadFromPBP(pbp, PBP_ICON0_PNG);
	contents->picture = ReadFromPBP(pbp, PBP_PIC1_PNG);
	return true;
}

const char *Kind(IdentifiedFileType type) {
	switch (type) {
	case IdentifiedFileType::PSP_ISO:
	case IdentifiedFileType::PSP_ISO_NP:
		return "disc";
	case IdentifiedFileType::PSP_PBP:
	case IdentifiedFileType::PSP_PBP_DIRECTORY:  // A PBP that is already in a PSP/GAME folder.
		return "package";
	case IdentifiedFileType::PSP_PS1_PBP:
	case IdentifiedFileType::PSX_ISO:
		return "ps1";
	case IdentifiedFileType::PSP_UMD_VIDEO_ISO:
		return "video";
	case IdentifiedFileType::PSP_ELF:
		return "program";
	default:
		return "unknown";
	}
}

// A file inside a package.
class ItemLoader : public FileLoader {
public:
	ItemLoader(PkgReader *package, const PkgItem &item) : package_(package), item_(item) {}
	bool Exists() override { return true; }
	bool IsDirectory() override { return false; }
	s64 FileSize() override { return (s64)item_.dataSize; }
	Path GetPath() const override { return Path(PkgItemInstallPath(item_)); }
	size_t ReadAt(s64 position, size_t bytes, size_t count, void *data, Flags) override {
		if (position < 0 || (u64)position >= item_.dataSize || bytes == 0) {
			return 0;
		}
		count = (size_t)std::min<u64>(count, (item_.dataSize - position) / bytes);
		return count > 0 && package_->ReadItemData(item_, position, bytes * count, (u8 *)data) ? count : 0;
	}

private:
	PkgReader *package_;
	const PkgItem &item_;
};

// The executable of a whole game that was sold as a package.
const PkgItem *GameIn(const PkgInfo &info) {
	for (const PkgItem &item : info.items) {
		if (PkgItemInstallPath(item) == "EBOOT.PBP" && !item.IsDirectory() && item.dataSize > 0) {
			return &item;
		}
	}
	return nullptr;
}

// An update brings a new executable for a disc, an add-on only files.
const char *PackageKind(const PkgInfo &info) {
	if (GameIn(info)) {
		return "game";
	}
	// It names a folder.
	if (!IsSafePathComponent(info.isGameUpdate ? info.discId : info.titleId)) {
		return "unknown";
	}
	bool installs = false;
	for (const PkgItem &item : info.items) {
		installs = installs || (!PkgItemInstallPath(item).empty() && !item.IsDirectory() && item.dataSize > 0);
	}
	if (!installs) {
		return "unknown";
	}
	return info.isGameUpdate ? "update" : "addon";
}

const char *DescribePackage(const PkgInfo &info, json::JsonWriter *json) {
	const char *kind = PackageKind(info);
	if (!strcmp(kind, "unknown")) {
		return kind;
	}
	json->writeString("DISC_ID", ReplaceInvalidUTF8(info.isGameUpdate ? info.discId : info.titleId));
	json->writeString("TITLE", ReplaceInvalidUTF8(info.title));
	if (info.isGameUpdate) {
		json->writeString("DISC_VERSION", ReplaceInvalidUTF8(info.discVersion));
		json->writeString("APP_VER", ReplaceInvalidUTF8(info.appVer));
	}
	return kind;
}

const char *DescribeStick(StickFolder &stick, json::JsonWriter *json) {
	json->writeString("DISC_ID", stick.DiscID());
	ParamSFOData about;
	const std::vector<u8> sfo = AboutPBP(stick.Read(stick.IsUpdate() ? "PBOOT.PBP" : "PARAM.PBP", LARGEST_PART * 4));
	const bool knows = !sfo.empty() && about.ReadSFO(sfo);
	for (const char *key : {"DISC_VERSION", "APP_VER"}) {
		if (knows && stick.IsUpdate() && about.HasKey(key)) {
			json->writeString(key, ReplaceInvalidUTF8(about.GetValueString(key)));
		}
	}
	json->writeString("TITLE", ReplaceInvalidUTF8(knows && about.HasKey("TITLE") ? about.GetValueString("TITLE") : stick.FirstName()));
	return stick.IsUpdate() ? "update" : "addon";
}

// Whether there is such a picture, and in the folder if one is given.
bool Write(const char *folder, const char *name, const std::vector<u8> &data) {
	return !data.empty() && (!folder || File::WriteDataToFile(false, data.data(), data.size(), Path(std::string(folder)) / name));
}

std::string Describe(const std::string &file, const char *art) {
	json::JsonWriter json;
	json.begin();
	std::unique_ptr<FileLoader> packed;
	std::unique_ptr<FileLoader> loader(ConstructFileLoader(Path(file)));
	std::string error;
	IdentifiedFileType type = loader->Exists() && !loader->IsDirectory() ? Identify_File(loader.get(), &error) : IdentifiedFileType::UNKNOWN;

	PkgReader package;
	const bool isPackage = type == IdentifiedFileType::PSP_PKG && package.Open(loader.get(), &error);
	const PkgItem *game = isPackage ? GameIn(package.Info()) : nullptr;
	if (game) {
		std::unique_ptr<FileLoader> inside(new ItemLoader(&package, *game));
		type = Identify_File(inside.get(), &error);
		json.writeBool("packed", true);
		packed = std::move(loader);
		loader = std::move(inside);
	}

	Contents contents;
	const char *kind = Kind(type);
	if (type == IdentifiedFileType::PSP_ISO || type == IdentifiedFileType::PSP_ISO_NP) {
		if (!ReadDisc(loader.get(), &contents)) {
			kind = "unknown";
		}
	} else if (type == IdentifiedFileType::PSP_PBP || type == IdentifiedFileType::PSP_PBP_DIRECTORY) {
		if (!ReadPBP(loader.get(), &contents)) {
			kind = "unknown";
		}
	} else if (isPackage && !game) {
		kind = DescribePackage(package.Info(), &json);
	} else if (type == IdentifiedFileType::ARCHIVE_ZIP) {
		StickFolder stick{Path(file)};
		if (stick.IsValid()) {
			kind = DescribeStick(stick, &json);
		}
	}
	json.writeString("kind", kind);

	ParamSFOData about;
	if (!contents.about.empty() && about.ReadSFO(contents.about)) {
		for (const char *key : {"DISC_ID", "TITLE", "CATEGORY", "DISC_VERSION", "APP_VER"}) {
			if (about.HasKey(key)) {
				json.writeString(key, ReplaceInvalidUTF8(about.GetValueString(key)));
			}
		}
		json.pushDict("titles");
		for (int language = 0; language < 16; language++) {
			const std::string key = "TITLE_" + std::to_string(language);
			if (about.HasKey(key)) {
				json.writeString(std::to_string(language), ReplaceInvalidUTF8(about.GetValueString(key)));
			}
		}
		json.pop();
	}
	json.writeBool("icon", Write(art, "icon.png", contents.icon));
	json.writeBool("picture", Write(art, "picture.png", contents.picture));
	json.end();
	return json.str();
}

int32_t Give(const std::string &text, char *out, int32_t size) {
	if (out && (int32_t)text.size() < size) {
		memcpy(out, text.c_str(), text.size() + 1);
	}
	return (int32_t)text.size();
}

}  // namespace

int32_t potoo_engine_read(const char *file, const char *art, char *out, int32_t size) {
	if (!file) {
		return 0;
	}
	return Give(Describe(file, art), out, size);
}

int32_t potoo_engine_pairs(char *out, int32_t size) {
	__AdhocServerInit();
	json::JsonWriter json;
	json.begin();
	std::set<std::string> known;
	for (const db_crosslink &link : crosslinks) {
		if (known.insert(link.id_from).second) {
			json.writeString(link.id_from, link.id_to);
		}
	}
	json.end();
	return Give(json.str(), out, size);
}

int32_t potoo_engine_unpack(const char *file, const char *folder) {
	if (!file || !folder) {
		return 1;
	}
	std::unique_ptr<FileLoader> loader(ConstructFileLoader(Path(std::string(file))));
	std::string error;
	if (loader->Exists() && Identify_File(loader.get(), &error) == IdentifiedFileType::ARCHIVE_ZIP) {
		return StickFolder(Path(std::string(file))).WriteTo(Path(std::string(folder))) ? 0 : 1;
	}
	PkgReader reader;
	return loader->Exists() && reader.Open(loader.get(), &error) && strcmp(PackageKind(reader.Info()), "unknown") && InstallPkg(reader, Path(std::string(folder)), nullptr, &error) ? 0 : 1;
}
