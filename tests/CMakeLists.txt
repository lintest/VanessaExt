add_executable(ProcessUtilsTest
	ProcessUtilsTest.cpp
	../src/ProcessUtils.cpp
	../src/ProcessUtils.h
)

target_include_directories(ProcessUtilsTest PRIVATE
	../src
	../include
)

target_compile_features(ProcessUtilsTest PRIVATE cxx_std_17)
target_link_libraries(ProcessUtilsTest PRIVATE Threads::Threads ${CMAKE_DL_LIBS})

if(MSVC)
	target_compile_definitions(ProcessUtilsTest PRIVATE
		_WINDOWS
		UNICODE
		_UNICODE
		_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
	)
	target_compile_options(ProcessUtilsTest PRIVATE /utf-8)
endif()

set_target_properties(ProcessUtilsTest PROPERTIES
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
	PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
)

add_test(NAME ProcessUtilsTest COMMAND ProcessUtilsTest)

if(WITH_BOOST)
	add_executable(RegExpTest
		RegExpTest.cpp
		../src/RegExpEngine.cpp
		../src/RegExpEngine.h
		../src/RegExpCaseFold.inc
	)

	target_include_directories(RegExpTest PRIVATE
		../src
		../include
		${Boost_INCLUDE_DIRS}
	)
	target_compile_features(RegExpTest PRIVATE cxx_std_17)
	target_compile_definitions(RegExpTest PRIVATE USE_BOOST)
	target_link_libraries(RegExpTest PRIVATE Threads::Threads ${Boost_LIBRARIES})

	if(MSVC)
		target_compile_definitions(RegExpTest PRIVATE
			_WINDOWS
			UNICODE
			_UNICODE
			_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
		)
		target_compile_options(RegExpTest PRIVATE /utf-8)
	endif()

	set_target_properties(RegExpTest PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
		PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
	)

	add_test(NAME RegExpTest COMMAND RegExpTest)
endif()

if(WIN32)
	add_executable(IsolatedDesktopTest
		IsolatedDesktopTest.cpp
		../src/IsolatedDesktop.cpp
		../src/IsolatedDesktop.h
		../src/ProcessUtils.cpp
		../src/ProcessUtils.h
	)

	target_include_directories(IsolatedDesktopTest PRIVATE
		../src
		../include
	)

	target_compile_features(IsolatedDesktopTest PRIVATE cxx_std_17)
	target_link_libraries(IsolatedDesktopTest PRIVATE Threads::Threads)

	if(MSVC)
		target_compile_definitions(IsolatedDesktopTest PRIVATE
			_WINDOWS
			UNICODE
			_UNICODE
			_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
		)
		target_compile_options(IsolatedDesktopTest PRIVATE /utf-8)
	endif()

	set_target_properties(IsolatedDesktopTest PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
		PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
	)

	add_test(NAME IsolatedDesktopTest COMMAND IsolatedDesktopTest)
endif()
