if(USE_LFS STREQUAL ON)
	find_package(CURL)

	if(NOT CURL_FOUND)
		message(FATAL_ERROR "CURL not found. Set CMAKE_PREFIX_PATH if it is installed outside of the default search path.")
	endif()

	list(APPEND LIBGIT2_SYSTEM_INCLUDES ${CURL_INCLUDE_DIRS})
	list(APPEND LIBGIT2_SYSTEM_LIBS ${CURL_LIBRARIES})
	list(APPEND LIBGIT2_PC_LIBS ${CURL_LIBRARIES})

	set(GIT_LFS 1)
	add_feature_info(LFS ON "using cURL")
elseif(USE_LFS STREQUAL OFF OR USE_LFS STREQUAL "")
	add_feature_info(LFS OFF "Git LFS filter support")
else()
	message(FATAL_ERROR "unknown LFS option: ${USE_LFS}")
endif()
