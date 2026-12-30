#!/bin/bash
# Makes the two archives of a release in the folder OUT.
#
# potoo-ppsspp.tar.gz is what a build host downloads: the Mac app, the framework for iPhone and iPad, the reader
# and the files all of them need. PPSSPP.xcframework.zip is for an app that carries the engine itself, on a device
# or in the simulator. The files the engine needs are in its folder assets.
#
# VERSION is the engine's, like 2.0.3-potoo.1.
#
#   pack.sh MAC_BUILD IOS_BUILD SIMULATOR_BUILD OUT VERSION
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
mac=$1 ios=$2 simulator=$3 out=$4 version=$5
folder=$(mktemp -d)
trap 'rm -rf "$folder"' EXIT

find_one() {
	local found
	found=$(find "$1" -name "$2" -type "$3" | head -1)
	[ -n "$found" ] || { echo "$2 isn't in $1" >&2; exit 1; }
	echo "$found"
}

mkdir -p "$folder/host" "$folder/mac" "$out"
cp -R "$here/ppsspp/assets" "$folder/assets"

cp -R "$(find_one "$mac" PPSSPP.app d)" "$folder/mac/"
codesign --force --sign - "$folder/mac/PPSSPP.app/Contents/Frameworks/libpotoo-ppsspp.dylib"
codesign --force --sign - --options runtime --entitlements "$here/potoo/mac/PPSSPP.entitlements" "$folder/mac/PPSSPP.app"

reader=$folder/host/potoo-reader
cp "$(find_one "$mac" potoo-reader f)" "$reader"
cp "$(find_one "$mac" libpotoo-ppsspp.dylib f)" "$folder/host/"
otool -l "$reader" | sed -n 's/^ *path \(.*\) (offset [0-9]*)$/\1/p' | while IFS= read -r path; do
	install_name_tool -delete_rpath "$path" "$reader"
done
install_name_tool -add_rpath @executable_path "$reader"
codesign --force --sign - "$folder/host/libpotoo-ppsspp.dylib" "$reader"

"$reader" --pairs > "$folder/assets/pairs.json"

make_framework() {
	local framework=$2/PPSSPP.framework
	mkdir -p "$framework"
	cp "$(find_one "$1" libpotoo-ppsspp.dylib f)" "$framework/PPSSPP"
	strip -x "$framework/PPSSPP"
	install_name_tool -id @rpath/PPSSPP.framework/PPSSPP "$framework/PPSSPP"
	cp "$here/potoo/ios/Info.plist" "$framework/Info.plist"
	plutil -replace CFBundleSupportedPlatforms -json "[\"$3\"]" "$framework/Info.plist"
	plutil -replace CFBundleShortVersionString -string "${version%%-*}" "$framework/Info.plist"
	plutil -replace CFBundleVersion -string "${version##*.}" "$framework/Info.plist"
	plutil -replace PotooEngineVersion -string "$version" "$framework/Info.plist"
	plutil -convert binary1 "$framework/Info.plist"
}

make_framework "$ios" "$folder/ios" iPhoneOS
codesign --force --sign - "$folder/ios/PPSSPP.framework"
tar -czf "$out/potoo-ppsspp.tar.gz" -C "$folder" assets host ios mac

carried=$folder/carried
slices=()
for slice in "$ios iPhoneOS" "$simulator iPhoneSimulator"; do
	platform=${slice##* }
	make_framework "${slice% *}" "$carried/$platform" "$platform"
	cp -R "$folder/assets" "$carried/$platform/PPSSPP.framework/assets"
	codesign --force --sign - "$carried/$platform/PPSSPP.framework"
	slices+=(-framework "$carried/$platform/PPSSPP.framework")
done
xcodebuild -create-xcframework "${slices[@]}" -output "$carried/PPSSPP.xcframework" > /dev/null
ditto -c -k --norsrc --noextattr --keepParent "$carried/PPSSPP.xcframework" "$out/PPSSPP.xcframework.zip"
