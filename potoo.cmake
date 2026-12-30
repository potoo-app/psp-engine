# Given to an unmodified PPSSPP with -DCMAKE_PROJECT_PPSSPP_INCLUDE. PPSSPP asks for HTTPS only where nothing
# set this before, and naett would start a thread that never ends.
set(HTTPS_NOT_AVAILABLE ON)
set(POTOO_ENGINE "${CMAKE_CURRENT_LIST_DIR}")
cmake_language(DEFER CALL include "${POTOO_ENGINE}/potoo/targets.cmake")
