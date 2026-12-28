cmake_minimum_required(VERSION 3.25)
project(Chrono VERSION 2.1.0 LANGUAGES C CXX RC)

set_source_files_properties(res/chrono.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/chrono.ico")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static runtime: Chrono.exe runs on any Windows 10/11 without installing anything.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# The Opus decoder of the library's sounds: the CELT part of libopus 1.5.2 as published (its COPYING
# is beside it), and only its decoder.
add_library(celt STATIC
  third_party/opus/celt/bands.c
  third_party/opus/celt/celt.c
  third_party/opus/celt/celt_decoder.c
  third_party/opus/celt/celt_lpc.c
  third_party/opus/celt/cwrs.c
  third_party/opus/celt/entcode.c
  third_party/opus/celt/entdec.c
  third_party/opus/celt/entenc.c
  third_party/opus/celt/kiss_fft.c
  third_party/opus/celt/laplace.c
  third_party/opus/celt/mathops.c
  third_party/opus/celt/mdct.c
  third_party/opus/celt/modes.c
  third_party/opus/celt/pitch.c
  third_party/opus/celt/quant_bands.c
  third_party/opus/celt/rate.c
  third_party/opus/celt/vq.c
)
target_include_directories(celt PUBLIC third_party/opus/include third_party/opus/celt)
target_compile_definitions(celt PRIVATE OPUS_BUILD USE_ALLOCA)
target_compile_options(celt PRIVATE /w /Gy)
# The editor's shaders, each entry point of src/edit.hlsl a header with its bytes.
foreach(shader vertex premultiplied base copy blur finish)
  set(profile ps_4_0)
  if(shader STREQUAL vertex)
    set(profile vs_4_0)
  endif()
  set(header ${CMAKE_BINARY_DIR}/shaders/edit_${shader}.h)
  add_custom_command(OUTPUT ${header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/shaders
    COMMAND fxc /nologo /O3 /T ${profile} /E ${shader} /Vn edit_${shader} /Fh ${header} ${CMAKE_SOURCE_DIR}/src/edit.hlsl
    DEPENDS src/edit.hlsl VERBATIM)
  list(APPEND EDIT_SHADERS ${header})
endforeach()

add_executable(Chrono WIN32
  src/main.cpp
  src/gfx.cpp
  src/edit_files.cpp
  src/edit_render.cpp
  src/viewer_compare.cpp
  src/viewer_wallpaper.cpp
  src/viewer_edit.cpp
  ${EDIT_SHADERS}
  src/image.cpp
  src/svg.cpp
  src/animation.cpp
  src/reel.cpp
  src/photo_card.cpp
  src/giant.cpp
  src/library.cpp
  src/library_draw.cpp
  src/library_ui.cpp
  src/library_keys.cpp
  src/library_bar.cpp
  src/library_settings.cpp
  src/library_clip.cpp
  src/widgets.cpp
  src/actions.cpp
  src/cursors.cpp
  src/webp.cpp
  src/mpv.cpp
  src/player.cpp
  src/media.cpp
  src/measure.cpp
  src/viewer_ui.cpp
  src/settings.cpp
  src/sounds.cpp
  src/opus.cpp
  src/library_about.cpp
  src/store.cpp
  src/library_file.cpp
  src/thumbs.cpp
  src/shapes.cpp
  src/library_mosaic.cpp
  src/listing.cpp
  src/viewer.cpp
  src/viewer_draw.cpp
  src/viewer_video.cpp
  res/chrono.rc
  res/assets.rc
  res/cursors.rc
  res/sounds.rc
  res/chrono.manifest
)
target_include_directories(Chrono PRIVATE ${CMAKE_BINARY_DIR})
target_compile_options(Chrono PRIVATE /utf-8 /W3 /permissive- /EHsc /Zc:__cplusplus)
target_compile_definitions(Chrono PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  CHRONO_VERSION="${PROJECT_VERSION}")
target_link_libraries(Chrono PRIVATE celt
  d3d11 dxgi d2d1 dxguid dwrite dcomp windowscodecs dwmapi shlwapi shcore ole32 shell32 user32 gdi32 advapi32 avrt imm32)

# The video engine goes beside Chrono.exe (an LGPL build of libmpv, put in vendor/: see the README).
add_custom_command(TARGET Chrono POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
  ${CMAKE_SOURCE_DIR}/vendor/libmpv-2.dll $<TARGET_FILE_DIR:Chrono>)

# Test tool (not part of Chrono): screenshots that include DirectComposition windows.
add_executable(capture tools/capture.cpp)
target_compile_definitions(capture PRIVATE UNICODE _UNICODE)
target_link_libraries(capture PRIVATE d3d11 dxgi windowscodecs ole32 user32)

# Test tool (not part of Chrono): runs a program as on a very weak PC.
add_executable(weak tools/weak.cpp)
target_compile_options(weak PRIVATE /utf-8 /W3 /permissive- /EHsc)
target_compile_definitions(weak PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# Test tool (not part of Chrono): the editor's arithmetic, its engine and the files it writes, how
# folders are listed, how library.json is read and kept, and the text field's keys, without a window.
add_executable(edit-check tools/edit-check.cpp src/edit_files.cpp src/edit_render.cpp ${EDIT_SHADERS}
  src/gfx.cpp src/image.cpp src/svg.cpp src/animation.cpp src/reel.cpp src/photo_card.cpp src/webp.cpp
  src/widgets.cpp src/library_file.cpp)
target_include_directories(edit-check PRIVATE src ${CMAKE_BINARY_DIR})
target_compile_options(edit-check PRIVATE /utf-8 /W3 /permissive- /EHsc /Zc:__cplusplus)
target_compile_definitions(edit-check PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(edit-check PRIVATE d3d11 dxgi d2d1 dxguid dwrite dcomp windowscodecs shlwapi ole32 user32
  imm32)
