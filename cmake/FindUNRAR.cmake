# FindUNRAR.cmake
#
# Find the system libunrar development library, which provides the classic
# RAR DLL API (RAROpenArchiveEx, RARReadHeaderEx, RARProcessFile, ...).
#
# The API is described by <unrar/dll.hpp>, the header shipped with the
# library; CMake adds the directory containing it to the include path so the
# backend can #include <unrar/dll.hpp> without copying it into this project.
#
# Imported target:
#   UNRAR::UNRAR - link against the library
#
# Variables:
#   UNRAR_INCLUDE_DIR - directory containing unrar/dll.hpp
#   UNRAR_LIBRARY     - the library to link

find_path(
  UNRAR_INCLUDE_DIR
  NAMES unrar/dll.hpp)

find_library(UNRAR_LIBRARY NAMES unrar)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(UNRAR
  REQUIRED_VARS UNRAR_LIBRARY UNRAR_INCLUDE_DIR)

if(UNRAR_FOUND AND NOT TARGET UNRAR::UNRAR)
  add_library(UNRAR::UNRAR UNKNOWN IMPORTED)
  set_target_properties(
    UNRAR::UNRAR
    PROPERTIES IMPORTED_LOCATION "${UNRAR_LIBRARY}"
               INTERFACE_INCLUDE_DIRECTORIES "${UNRAR_INCLUDE_DIR}")
endif()

mark_as_advanced(UNRAR_INCLUDE_DIR UNRAR_LIBRARY)
