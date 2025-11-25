cmake_minimum_required(VERSION 3.7)

project(CoinClock)

find_package(SDL2 REQUIRED)
find_package(SDL2_ttf REQUIRED)
find_package(SDL2_mixer REQUIRED)
find_package(PkgConfig REQUIRED)

pkg_check_modules(THEORA REQUIRED theora theoradec ogg vorbis vorbisfile)


add_executable(CoinClock main.cpp)

# target_sources(CoinClock PRIVATE)

target_include_directories(CoinClock PRIVATE ${THEORA_INCLUDE_DIRS})
target_link_libraries(CoinClock
    SDL2::SDL2 SDL2_ttf::SDL2_ttf SDL2_mixer::SDL2_mixer
    ${THEORA_LIBRARIES})
