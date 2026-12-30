// What a file is, for whoever adds it to a library: read without starting a game.
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "potoo/potoo_engine.h"

#include "Common/Data/Encoding/Utf8.h"
#include "Common/Data/Format/JSONWriter.h"
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Core/ELF/PBPReader.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/BlockDevices.h"
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/Loaders.h"
#include "Core/Util/PathUtil.h"
#include "Core/Util/PkgUnpack.h"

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

// An update brings a new executable for a disc, an add-on only files. A whole game sold as a package is neither.
const char *PackageKind(const PkgInfo &info) {
	// It names a folder.
	if (!IsSafePathComponent(info.isGameUpdate ? info.discId : info.titleId)) {
		return "unknown";
	}
	bool installs = false;
	for (const PkgItem &item : info.items) {
		const std::string path = PkgItemInstallPath(item);
		if (path == "EBOOT.PBP") {
			return "unknown";
		}
		installs = installs || (!path.empty() && !item.IsDirectory() && item.dataSize > 0);
	}
	if (!installs) {
		return "unknown";
	}
	return info.isGameUpdate ? "update" : "addon";
}

const char *DescribePackage(FileLoader *loader, json::JsonWriter *json) {
	PkgReader reader;
	std::string error;
	if (!reader.Open(loader, &error)) {
		return "unknown";
	}
	const PkgInfo &info = reader.Info();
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

// Whether there is such a picture, and in the folder if one is given.
bool Write(const char *folder, const char *name, const std::vector<u8> &data) {
	return !data.empty() && (!folder || File::WriteDataToFile(false, data.data(), data.size(), Path(std::string(folder)) / name));
}

std::string Describe(const std::string &file, const char *art) {
	json::JsonWriter json;
	json.begin();
	std::unique_ptr<FileLoader> loader(ConstructFileLoader(Path(file)));
	std::string error;
	const IdentifiedFileType type = loader->Exists() && !loader->IsDirectory() ? Identify_File(loader.get(), &error) : IdentifiedFileType::UNKNOWN;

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
	} else if (type == IdentifiedFileType::PSP_PKG) {
		kind = DescribePackage(loader.get(), &json);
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

}  // namespace

int32_t potoo_engine_read(const char *file, const char *art, char *out, int32_t size) {
	if (!file) {
		return 0;
	}
	const std::string text = Describe(file, art);
	if (out && (int32_t)text.size() < size) {
		memcpy(out, text.c_str(), text.size() + 1);
	}
	return (int32_t)text.size();
}

int32_t potoo_engine_unpack(const char *file, const char *folder) {
	if (!file || !folder) {
		return 1;
	}
	std::unique_ptr<FileLoader> loader(ConstructFileLoader(Path(std::string(file))));
	PkgReader reader;
	std::string error;
	return loader->Exists() && reader.Open(loader.get(), &error) && strcmp(PackageKind(reader.Info()), "unknown") && InstallPkg(reader, Path(std::string(folder)), nullptr, &error) ? 0 : 1;
}
