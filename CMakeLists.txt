cmake_minimum_required(VERSION 3.16)
project(aroma_filemanager C)

# Standalone Android NDK build; no obsolete platform-private libraries needed.
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_EXTENSIONS ON)
add_executable(aroma_filemanager
  libs/zlib/adler32.c
  libs/zlib/crc32.c
  libs/zlib/infback.c
  libs/zlib/inffast.c
  libs/zlib/inflate.c
  libs/zlib/inftrees.c
  libs/zlib/zutil.c
  libs/png/png.c
  libs/png/pngerror.c
  libs/png/pnggccrd.c
  libs/png/pngget.c
  libs/png/pngmem.c
  libs/png/pngpread.c
  libs/png/pngread.c
  libs/png/pngrio.c
  libs/png/pngrtran.c
  libs/png/pngrutil.c
  libs/png/pngset.c
  libs/png/pngtrans.c
  libs/png/pngvcrd.c
  libs/minutf8/minutf8.c
  libs/minzip/DirUtil.c
  libs/minzip/Hash.c
  libs/minzip/Inlines.c
  libs/minzip/SysUtil.c
  libs/minzip/Zip.c
  libs/freetype/autofit/autofit.c
  libs/freetype/base/basepic.c
  libs/freetype/base/ftapi.c
  libs/freetype/base/ftbase.c
  libs/freetype/base/ftbbox.c
  libs/freetype/base/ftbitmap.c
  libs/freetype/base/ftglyph.c
  libs/freetype/base/ftinit.c
  libs/freetype/base/ftpic.c
  libs/freetype/base/ftstroke.c
  libs/freetype/base/ftsynth.c
  libs/freetype/base/ftsystem.c
  libs/freetype/cff/cff.c
  libs/freetype/pshinter/pshinter.c
  libs/freetype/psnames/psnames.c
  libs/freetype/raster/raster.c
  libs/freetype/sfnt/sfnt.c
  libs/freetype/smooth/smooth.c
  libs/freetype/truetype/truetype.c
  libs/freetype/base/ftlcdfil.c
  src/aroma_openpty.c
  src/controls/aroma_controls.c
  src/controls/aroma_control_button.c
  src/controls/aroma_control_check.c
  src/controls/aroma_control_checkbox.c
  src/controls/aroma_control_console.c
  src/controls/aroma_control_edit.c
  src/controls/aroma_control_filebox.c
  src/controls/aroma_control_ime.c
  src/controls/aroma_control_ime2.c
  src/controls/aroma_control_imgbutton.c
  src/controls/aroma_control_label.c
  src/controls/aroma_control_menubox.c
  src/controls/aroma_control_optbox.c
  src/controls/aroma_control_progress.c
  src/controls/aroma_control_textbox.c
  src/controls/aroma_control_threads.c
  src/libs/aroma_array.c
  src/libs/aroma_freetype.c
  src/libs/aroma_graph.c
  src/libs/aroma_input.c
  src/libs/aroma_languages.c
  src/libs/aroma_libs.c
  src/libs/aroma_memory.c
  src/libs/aroma_png.c
  src/libs/aroma_zip.c
  src/main/aroma.c
  src/main/aroma_ui.c
)
target_include_directories(aroma_filemanager PRIVATE include src)
target_compile_definitions(aroma_filemanager PRIVATE
  _GNU_SOURCE _AROMA_NODEBUG FT2_BUILD_LIBRARY=1 DARWIN_NO_CARBON
  AROMA_NAME="AROMA Filemanager" AROMA_VERSION="1.92"
  AROMA_BUILD="recovery" AROMA_BUILD_CN="Degung Gamelan")
# Legacy sources use tentative definitions shared across translation units.
target_compile_options(aroma_filemanager PRIVATE -fcommon -fgnu89-inline -ffunction-sections -fdata-sections)
target_link_options(aroma_filemanager PRIVATE -Wl,--gc-sections)
target_link_libraries(aroma_filemanager PRIVATE m)
if(ANDROID)
  # A static binary also works when recovery has no matching /system linker.
  target_link_options(aroma_filemanager PRIVATE -static)
else()
  target_link_libraries(aroma_filemanager PRIVATE pthread)
endif()

option(AROMA_BUILD_TESTS "Build native/QEMU recovery tests" OFF)
if(AROMA_BUILD_TESTS)
  get_target_property(aroma_sources aroma_filemanager SOURCES)
  set(test_sources ${aroma_sources})
  list(FILTER test_sources INCLUDE REGEX "^libs/(zlib|minzip)/")
  add_executable(recovery_native_tests tests/native_recovery_test.c
    src/aroma_openpty.c ${test_sources})
  target_include_directories(recovery_native_tests PRIVATE include libs src)
  target_compile_definitions(recovery_native_tests PRIVATE _GNU_SOURCE)
  target_compile_options(recovery_native_tests PRIVATE -fcommon -fgnu89-inline)
  if(ANDROID)
    target_link_options(recovery_native_tests PRIVATE -static)
  endif()

  # DRM backend regression: production fb_drm.c against an emulated kernel
  # DRM interface (FIFO card + wrapped ioctl/mmap). No display hardware or
  # /dev/dri needed, so it also runs inside the QEMU chroot.
  add_executable(drm_backend_tests tests/drm_backend_test.c)
  target_include_directories(drm_backend_tests PRIVATE include libs src)
  target_compile_definitions(drm_backend_tests PRIVATE _GNU_SOURCE)
  target_compile_options(drm_backend_tests PRIVATE -fcommon -fgnu89-inline)
  target_link_options(drm_backend_tests PRIVATE -Wl,--wrap=ioctl,--wrap=mmap)
  target_link_libraries(drm_backend_tests PRIVATE m)
  if(ANDROID)
    target_link_options(drm_backend_tests PRIVATE -static)
  else()
    target_link_libraries(drm_backend_tests PRIVATE pthread)
  endif()
endif()
