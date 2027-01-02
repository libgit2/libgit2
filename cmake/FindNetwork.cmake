# Find Network.framework
# This will define :
#
# NETWORK_FOUND
# NETWORK_LIBRARIES
# NETWORK_LDFLAGS
#

find_path(NETWORK_INCLUDE_DIR NAMES Network.h)
find_library(NETWORK_LIBRARIES NAMES Network)
if(NETWORK_INCLUDE_DIR AND NETWORK_LIBRARIES)
	if(NOT Network_FIND_QUIETLY)
		message(STATUS "Found Network Framework ${NETWORK_LIBRARIES}")
	endif()
	set(NETWORK_FOUND TRUE)
	set(NETWORK_LDFLAGS "-framework Network")
endif()

if(Network_FIND_REQUIRED AND NOT NETWORK_FOUND)
	message(FATAL_ERROR "Network Framework not found")
endif()

mark_as_advanced(
	NETWORK_INCLUDE_DIR
	NETWORK_LIBRARIES
)
