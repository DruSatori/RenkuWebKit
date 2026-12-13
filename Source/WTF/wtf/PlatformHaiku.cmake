list(APPEND WTF_SOURCES
    generic/MainThreadGeneric.cpp
    generic/WorkQueueGeneric.cpp

    haiku/CurrentProcessMemoryStatus.cpp
    haiku/FileSystemHaiku.cpp
    haiku/LanguageHaiku.cpp
    haiku/MemoryFootprintHaiku.cpp
    haiku/RunLoopHaiku.cpp

    posix/CPUTimePOSIX.cpp
    posix/FileHandlePOSIX.cpp
    posix/FileSystemPOSIX.cpp
    posix/MappedFileDataPOSIX.cpp
    posix/OSAllocatorPOSIX.cpp
    posix/ThreadingPOSIX.cpp

    text/unix/TextBreakIteratorInternalICUUnix.cpp

    unicode/icu/CollatorICU.cpp

    unix/LoggingUnix.cpp
    unix/MemoryPressureHandlerUnix.cpp
    unix/UniStdExtrasUnix.cpp
)

# clang emits calls to __muloti4 there, which libgcc does not have.
if (COMPILER_IS_CLANG AND WTF_CPU_ARM64)
    list(APPEND WTF_SOURCES haiku/Muloti4Haiku.cpp)
endif ()

list(APPEND WTF_PUBLIC_HEADERS
    haiku/BeDC.h
    haiku/CurrentProcessMemoryStatus.h

    unix/UnixFileDescriptor.h
)

list(APPEND WTF_LIBRARIES
    ${ZLIB_LIBRARIES}
    be execinfo
)

add_definitions(-D_DEFAULT_SOURCE)
