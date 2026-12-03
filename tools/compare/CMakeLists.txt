# Maul Audio against its rivals, on the same work: built and run on demand
# by tools/compare/run.sh, never by CI (timings are no gate). Each rival
# is fetched at a fixed commit, or as a release archive by its hash, so
# a run measures the same code until this file changes.

cmake_minimum_required(VERSION 3.25)
project(maul_audio_compare LANGUAGES C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)

# maul-audio from this checkout, Release, without its tests.
set(MAUL_AUDIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MAUL_AUDIO_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(MAUL_AUDIO_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(MAUL_AUDIO_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../.. maul-audio)

# The rivals. SOURCE_SUBDIR names no directory, so that FetchContent only
# downloads them; each is built below as the comparison needs it.
FetchContent_Declare(miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 877ea4a7c2601c7b0f2a44e83dfac42e6470fea6 # 0.11.26
    SOURCE_SUBDIR none)
FetchContent_Declare(steamaudio
    URL https://github.com/ValveSoftware/steam-audio/releases/download/v4.8.1/steamaudio_4.8.1.zip
    URL_HASH SHA256=4a0aa5ec1176f38f0b0993a37c2259d9e86f27e22d5e24f83ec4c3cb9a1d5449
    SOURCE_SUBDIR none)
FetchContent_Declare(resonance
    GIT_REPOSITORY https://github.com/resonance-audio/resonance-audio.git
    GIT_TAG 4556a46afd4ffae092aa281bfd072eb0279d3a29 # master, 2022
    SOURCE_SUBDIR none)
FetchContent_Declare(eigen
    GIT_REPOSITORY https://gitlab.com/libeigen/eigen.git
    GIT_TAG 3147391d946bb4b6c68edd901f2add6ac1f31f8c # 3.4.0
    SOURCE_SUBDIR none)
# Julien Pommier's PFFFT as Resonance Audio takes it (fftpack.c and
# pffft.c at the top), before this fork's restructuring.
FetchContent_Declare(pffft
    GIT_REPOSITORY https://github.com/marton78/pffft.git
    GIT_TAG 16490be31ba96c11eae52bde754351c05f604cda # 2014
    SOURCE_SUBDIR none)
FetchContent_Declare(speexdsp
    GIT_REPOSITORY https://github.com/xiph/speexdsp.git
    GIT_TAG 1b28a0f61bc31162979e1f26f3981fc3637095c8 # SpeexDSP-1.2.1
    SOURCE_SUBDIR none)
FetchContent_MakeAvailable(miniaudio steamaudio resonance eigen pffft speexdsp)

# Steam Audio's release binary, built with Intel IPP as Valve ships it.
add_library(phonon SHARED IMPORTED)
set_target_properties(phonon PROPERTIES
    IMPORTED_LOCATION ${steamaudio_SOURCE_DIR}/lib/linux-x64/libphonon.so
    INTERFACE_INCLUDE_DIRECTORIES ${steamaudio_SOURCE_DIR}/include)

# Resonance Audio from source, its own way, with its static API library.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(EIGEN3_DIR ${eigen_SOURCE_DIR}/ CACHE PATH "" FORCE)
set(PFFFT_DIR ${pffft_SOURCE_DIR}/ CACHE PATH "" FORCE)
set(BUILD_RESONANCE_AUDIO_API ON CACHE BOOL "" FORCE)
add_subdirectory(${resonance_SOURCE_DIR} resonance EXCLUDE_FROM_ALL)
target_include_directories(ResonanceAudioStatic INTERFACE
    ${resonance_SOURCE_DIR}/resonance_audio ${resonance_SOURCE_DIR}/platforms
    ${eigen_SOURCE_DIR})

# SpeexDSP's echo canceller and preprocessor, in floating point.
set(speex ${speexdsp_SOURCE_DIR}/libspeexdsp)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/speex/speexdsp_config_types.h
    "#ifndef SPEEXDSP_CONFIG_TYPES_H\n#define SPEEXDSP_CONFIG_TYPES_H\n#include <stdint.h>\n"
    "typedef int16_t spx_int16_t;\ntypedef uint16_t spx_uint16_t;\n"
    "typedef int32_t spx_int32_t;\ntypedef uint32_t spx_uint32_t;\n#endif\n")
add_library(speexdsp STATIC
    ${speex}/mdf.c ${speex}/preprocess.c ${speex}/filterbank.c ${speex}/fftwrap.c
    ${speex}/smallft.c)
target_include_directories(speexdsp PUBLIC ${speexdsp_SOURCE_DIR}/include
    ${CMAKE_CURRENT_BINARY_DIR}/speex)
target_compile_definitions(speexdsp PRIVATE FLOATING_POINT USE_SMALLFT EXPORT=)
set_target_properties(speexdsp PROPERTIES C_STANDARD 99)
target_link_libraries(speexdsp PRIVATE m)

add_executable(compare_spatial compare_spatial.cpp)
target_link_libraries(compare_spatial PRIVATE maul-audio phonon ResonanceAudioStatic)
target_compile_definitions(compare_spatial PRIVATE
    MAUD_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../data")

# WebRTC's audio processing module, built by run.sh with Meson into the
# prefix it passes (CMAKE_PREFIX_PATH); left out when it is absent.
find_package(PkgConfig REQUIRED)
pkg_check_modules(WEBRTC IMPORTED_TARGET webrtc-audio-processing-2)

add_executable(compare_voice compare_voice.cpp)
target_link_libraries(compare_voice PRIVATE maul-audio speexdsp)
if(WEBRTC_FOUND)
    target_link_libraries(compare_voice PRIVATE PkgConfig::WEBRTC)
    # Its headers include Abseil's, which its Meson build takes as a
    # subproject and does not install; run.sh passes their directory.
    target_include_directories(compare_voice PRIVATE ${COMPARE_ABSEIL_INCLUDE})
    target_compile_definitions(compare_voice PRIVATE MAUD_COMPARE_WEBRTC=1)
    set_target_properties(compare_voice PROPERTIES BUILD_RPATH "${WEBRTC_LIBRARY_DIRS}")
else()
    target_compile_definitions(compare_voice PRIVATE MAUD_COMPARE_WEBRTC=0)
endif()

# Echo cancellation quality at 48 kHz, by band (aec_quality.sh).
add_executable(aec_quality aec_quality.cpp)
target_include_directories(aec_quality PRIVATE ${miniaudio_SOURCE_DIR})
target_link_libraries(aec_quality PRIVATE maul-audio ${CMAKE_DL_LIBS} pthread m)
if(WEBRTC_FOUND)
    target_link_libraries(aec_quality PRIVATE PkgConfig::WEBRTC)
    target_include_directories(aec_quality PRIVATE ${COMPARE_ABSEIL_INCLUDE})
    target_compile_definitions(aec_quality PRIVATE MAUD_COMPARE_WEBRTC=1)
    set_target_properties(aec_quality PROPERTIES BUILD_RPATH "${WEBRTC_LIBRARY_DIRS}")
else()
    target_compile_definitions(aec_quality PRIVATE MAUD_COMPARE_WEBRTC=0)
endif()

add_executable(compare_device compare_device.c)
target_include_directories(compare_device PRIVATE ${miniaudio_SOURCE_DIR})
target_link_libraries(compare_device PRIVATE maul-audio ${CMAKE_DL_LIBS} pthread m)
