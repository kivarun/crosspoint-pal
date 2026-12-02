# Sleep-slideshow frame reproduction test: production ImageOnlyRenderer seams
# (candidate scan, Bitmap/PNGdec/JPEGDEC decode) against host FAST stubs, per
# test/sleep_slideshow_frames/SleepSlideshowFramesTest.cpp.

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# PNGdec: the same bitbank2 1.1.6 pin platformio.ini uses.
FetchContent_Declare(pngdec GIT_REPOSITORY https://github.com/bitbank2/PNGdec.git GIT_TAG 1.1.6)
FetchContent_Populate(pngdec)
set(PNGDEC_SOURCE_DIR "${pngdec_SOURCE_DIR}")
set(PNGDEC_INCLUDE_DIR "${PNGDEC_SOURCE_DIR}/src")
set(PNGDEC_SOURCES
  "${PNGDEC_SOURCE_DIR}/src/PNGdec.cpp"
  "${PNGDEC_SOURCE_DIR}/src/adler32.c"
  "${PNGDEC_SOURCE_DIR}/src/crc32.c"
  "${PNGDEC_SOURCE_DIR}/src/infback.c"
  "${PNGDEC_SOURCE_DIR}/src/inffast.c"
  "${PNGDEC_SOURCE_DIR}/src/inflate.c"
  "${PNGDEC_SOURCE_DIR}/src/inftrees.c"
  "${PNGDEC_SOURCE_DIR}/src/zutil.c"
)

# JPEGDEC: the same pinned upstream revision platformio.ini uses (pre-patch:
# the JPEGDEC progress-gray fixes apply only to the device build).
FetchContent_Declare(jpegdec
  GIT_REPOSITORY https://github.com/bitbank2/JPEGDEC.git
  GIT_TAG 86282979224c8a32fd51e091ed5a35b0c699a52b)
FetchContent_Populate(jpegdec)
set(JPEGDEC_SOURCE_DIR "${jpegdec_SOURCE_DIR}")
set(JPEGDEC_INCLUDE_DIR "${JPEGDEC_SOURCE_DIR}/src")
set(JPEGDEC_SOURCES "${JPEGDEC_SOURCE_DIR}/src/JPEGDEC.cpp")

add_executable(SleepSlideshowFramesTest
  SleepSlideshowFramesTest.cpp
  ${REPO_ROOT}/src/util/ImageOnlyRenderer.cpp
  ${REPO_ROOT}/src/util/SlideshowFailureRecord.cpp
  ${REPO_ROOT}/src/util/SlideshowFailureLog.cpp
  ${REPO_ROOT}/src/util/SlideshowState.cpp
  ${REPO_ROOT}/src/util/SlideshowFrameRun.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/Epub/Epub/converters
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/GfxRenderer/Bitmap.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BitmapHelpers.cpp
  ${REPO_ROOT}/lib/GfxRenderer/ToneLut.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageToFramebufferDecoder.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/PngToFramebufferConverter.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/JpegToFramebufferConverter.cpp
  ${PNGDEC_SOURCES}
  ${JPEGDEC_SOURCES}
)
target_include_directories(SleepSlideshowFramesTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/util
  ${REPO_ROOT}/lib
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Utf8
  ${PNGDEC_INCLUDE_DIR}
  ${JPEGDEC_INCLUDE_DIR}
)
target_compile_definitions(SleepSlideshowFramesTest PRIVATE memcpy_P=memcpy strcpy_P=strcpy strlen_P=strlen)
target_compile_options(SleepSlideshowFramesTest PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-include;cstring>")
target_link_libraries(SleepSlideshowFramesTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(SleepSlideshowFramesTest)
