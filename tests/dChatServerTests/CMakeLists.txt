set(DCHATSERVERTEST_SOURCES
	"ChatFriendRequestTests.cpp"
)

add_executable(dChatServerTests ${DCHATSERVERTEST_SOURCES})

if(APPLE)
	add_custom_target(dChatServerTestsLink
		${CMAKE_COMMAND} -E copy $<TARGET_FILE:MariaDB::ConnCpp> ${CMAKE_CURRENT_BINARY_DIR})

	add_dependencies(dChatServerTests dChatServerTestsLink)
endif()

target_include_directories(dChatServerTests PRIVATE
	"${PROJECT_SOURCE_DIR}/dChatServer"
	"${PROJECT_SOURCE_DIR}/dServer"
	"${PROJECT_SOURCE_DIR}/dChatFilter"
	"${PROJECT_SOURCE_DIR}/dWeb"
)

target_link_libraries(dChatServerTests ${COMMON_LIBRARIES} GTest::gtest_main
	dChatServer dChatFilter dServer mongoose dWeb)

gtest_discover_tests(dChatServerTests)
