set(DCHATSERVERTEST_SOURCES
	"ChatServerTestDependencies.cpp"
	"TeamContainerTests.cpp"
)

add_executable(dChatServerTests ${DCHATSERVERTEST_SOURCES})

target_include_directories(dChatServerTests PRIVATE
	"${PROJECT_SOURCE_DIR}/dChatServer"
	"${PROJECT_SOURCE_DIR}/dServer"
	"${PROJECT_SOURCE_DIR}/dChatFilter"
	"${PROJECT_SOURCE_DIR}/dWeb"
)

if(APPLE)
	add_custom_target(dChatServerTestsLink
		${CMAKE_COMMAND} -E copy $<TARGET_FILE:MariaDB::ConnCpp> ${CMAKE_CURRENT_BINARY_DIR})

	add_dependencies(dChatServerTests dChatServerTestsLink)
endif()

target_link_libraries(dChatServerTests ${COMMON_LIBRARIES} dChatFilter dChatServer dServer mongoose dWeb GTest::gtest_main)

gtest_discover_tests(dChatServerTests)
