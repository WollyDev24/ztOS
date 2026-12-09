add_library(ztcord_testlib STATIC
	../src/util.c
	../src/model.c
	../src/markdown.c
	../src/store.c
	../src/net/rate_limit.c
	../src/net/gateway_fsm.c
	../src/media/cache.c
)
target_include_directories(ztcord_testlib PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}/../src
	${CMAKE_CURRENT_SOURCE_DIR}/../src/net
	${CMAKE_CURRENT_SOURCE_DIR}/../src/media
)
target_compile_definitions(ztcord_testlib PUBLIC _GNU_SOURCE)
target_link_libraries(ztcord_testlib PUBLIC PkgConfig::JANSSON Threads::Threads m)

function(ztcord_test name)
	add_executable(${name} ${name}.c)
	target_link_libraries(${name} PRIVATE ztcord_testlib)
	add_test(NAME ${name} COMMAND ${name})
endfunction()

ztcord_test(test_util)
ztcord_test(test_model)
ztcord_test(test_markdown)
ztcord_test(test_store)
ztcord_test(test_rate_limit)
ztcord_test(test_gateway_fsm)
ztcord_test(test_cache)
