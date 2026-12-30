# Included by PPSSPP once its own targets are there (potoo.cmake).

# Only the engine's own calls are visible. Anything else the loader could share between two copies
# of this library in one process would keep state from the last game.
add_library(potoo-ppsspp SHARED ${POTOO_ENGINE}/potoo/potoo_engine.cpp ${POTOO_ENGINE}/potoo/potoo_engine.h ${POTOO_ENGINE}/potoo/follow.cpp ${POTOO_ENGINE}/potoo/follow.h ${POTOO_ENGINE}/potoo/read.cpp ${POTOO_ENGINE}/potoo/stick.cpp ${POTOO_ENGINE}/potoo/stick.h ${POTOO_ENGINE}/potoo/others.cpp ${POTOO_ENGINE}/potoo/others.h ${POTOO_ENGINE}/potoo/patch.cpp ${POTOO_ENGINE}/potoo/patch.h ${POTOO_ENGINE}/potoo/lan.cpp ${POTOO_ENGINE}/potoo/lan.h ${POTOO_ENGINE}/potoo/lan_engine.h ${POTOO_ENGINE}/potoo/sockets.cpp)
target_include_directories(potoo-ppsspp PRIVATE ${CMAKE_SOURCE_DIR} ${POTOO_ENGINE})
target_link_libraries(potoo-ppsspp PRIVATE Core 7zip ${CMAKE_THREAD_LIBS_INIT})
if(APPLE)
	target_link_options(potoo-ppsspp PRIVATE "LINKER:-exported_symbols_list,${POTOO_ENGINE}/potoo/exports.txt")
	set_target_properties(potoo-ppsspp PROPERTIES LINK_DEPENDS ${POTOO_ENGINE}/potoo/exports.txt)
	target_sources(potoo-ppsspp PRIVATE ${POTOO_ENGINE}/potoo/darwin.cpp ${POTOO_ENGINE}/potoo/share.h ${POTOO_ENGINE}/potoo/share.mm ${CMAKE_SOURCE_DIR}/Common/Render/Text/draw_text_cocoa.mm)
	set_source_files_properties(${POTOO_ENGINE}/potoo/share.mm ${CMAKE_SOURCE_DIR}/Common/Render/Text/draw_text_cocoa.mm PROPERTIES COMPILE_FLAGS -fobjc-arc)
	target_link_libraries(potoo-ppsspp PRIVATE "-framework Foundation -framework CoreGraphics -framework CoreText -framework QuartzCore -framework Metal -framework MetalPerformanceShaders -framework CoreVideo -framework IOSurface")
	if(IOS)
		target_link_libraries(potoo-ppsspp PRIVATE "-framework UIKit")
	else()
		target_link_libraries(potoo-ppsspp PRIVATE "-framework AppKit")
		# The app Potoo starts for a game on a Mac.
		add_executable(potoo-mac MACOSX_BUNDLE ${POTOO_ENGINE}/potoo/mac/main.mm ${POTOO_ENGINE}/potoo/lan_socket.cpp)
		foreach(language en de es fr ja zh-Hans zh-Hant)
			target_sources(potoo-mac PRIVATE ${POTOO_ENGINE}/potoo/mac/${language}.lproj/Localizable.strings)
			set_source_files_properties(${POTOO_ENGINE}/potoo/mac/${language}.lproj/Localizable.strings PROPERTIES MACOSX_PACKAGE_LOCATION Resources/${language}.lproj)
		endforeach()
		target_include_directories(potoo-mac PRIVATE ${CMAKE_SOURCE_DIR} ${POTOO_ENGINE})
		target_link_libraries(potoo-mac PRIVATE potoo-ppsspp "-framework AppKit -framework AudioToolbox -framework Carbon -framework GameController -framework QuartzCore")
		target_compile_options(potoo-mac PRIVATE -fobjc-arc -mmacosx-version-min=26.0)
		target_link_options(potoo-mac PRIVATE -mmacosx-version-min=26.0)
		set_target_properties(potoo-mac PROPERTIES
			OUTPUT_NAME PPSSPP
			MACOSX_BUNDLE_INFO_PLIST ${POTOO_ENGINE}/potoo/mac/Info.plist
			BUILD_WITH_INSTALL_RPATH ON
			INSTALL_RPATH @executable_path/../Frameworks)
		add_custom_command(TARGET potoo-mac POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_CONTENT_DIR:potoo-mac>/Frameworks
			COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:potoo-ppsspp> $<TARGET_BUNDLE_CONTENT_DIR:potoo-mac>/Frameworks/)
	endif()
else()
	target_link_options(potoo-ppsspp PRIVATE "LINKER:--version-script=${POTOO_ENGINE}/potoo/exports.map" LINKER:--no-undefined)
	set_target_properties(potoo-ppsspp PROPERTIES LINK_DEPENDS ${POTOO_ENGINE}/potoo/exports.map)
	target_link_libraries(potoo-ppsspp PRIVATE -Wl,--no-as-needed GL)
	# PPSSPP's own test program on lan.cpp, for the ad hoc pair tests (lan_pairs.py).
	add_executable(potoo-lan-headless ${CMAKE_SOURCE_DIR}/headless/Headless.cpp ${CMAKE_SOURCE_DIR}/headless/Compare.cpp ${CMAKE_SOURCE_DIR}/headless/ReverseEngineer.cpp ${POTOO_ENGINE}/potoo/lan.cpp ${POTOO_ENGINE}/potoo/lan_socket.cpp ${POTOO_ENGINE}/potoo/lan_standin.cpp)
	target_include_directories(potoo-lan-headless PRIVATE ${CMAKE_SOURCE_DIR} ${POTOO_ENGINE})
	target_link_libraries(potoo-lan-headless PRIVATE Core ${CMAKE_THREAD_LIBS_INIT} GL)
endif()

add_executable(potoo-rounds ${POTOO_ENGINE}/potoo/rounds.cpp)
target_link_libraries(potoo-rounds PRIVATE ${CMAKE_DL_LIBS} ${CMAKE_THREAD_LIBS_INIT})
set_target_properties(potoo-rounds PROPERTIES MACOSX_BUNDLE OFF)
if(APPLE)
	target_link_libraries(potoo-rounds PRIVATE "-framework CoreVideo")
endif()

# What a build host asks about the files it finds.
add_executable(potoo-reader ${POTOO_ENGINE}/potoo/reader.cpp)
target_link_libraries(potoo-reader PRIVATE potoo-ppsspp)
set_target_properties(potoo-reader PROPERTIES MACOSX_BUNDLE OFF)
