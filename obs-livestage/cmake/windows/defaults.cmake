# CMake Windows defaults module

include_guard(GLOBAL)

# Enable find_package targets to become globally available targets
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL TRUE)

option(LIVESTAGE_USE_LOCAL_DEPS "Use an existing OBS SDK and Qt without downloading or rebuilding dependencies" OFF)
if(NOT LIVESTAGE_USE_LOCAL_DEPS)
  include(buildspec)
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(
    CMAKE_INSTALL_PREFIX
    "$ENV{ALLUSERSPROFILE}/obs-studio/plugins"
    CACHE STRING
    "Default plugin installation directory"
    FORCE
  )
endif()
