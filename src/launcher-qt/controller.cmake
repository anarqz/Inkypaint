# SDL is used only for controller navigation. Build it statically in release packages,
# like the runtime, so users do not need another library installed.
find_package(SDL3 3.4.16 CONFIG QUIET)
if(NOT TARGET SDL3::SDL3)
    include(FetchContent)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    set(SDL_UNIX_CONSOLE_BUILD ON CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.18.tar.gz
        URL_HASH SHA256=c4b08b950bd29d83caae0ab8d884298d27046a9d30700fb42841c50992665c90)
    FetchContent_MakeAvailable(SDL3)
endif()
target_sources(inkypaint PRIVATE controllerinput.cpp controllerinput.h focusnav.cpp focusnav.h)
target_link_libraries(inkypaint PRIVATE SDL3::SDL3)
