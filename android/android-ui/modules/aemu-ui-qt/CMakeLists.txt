android_qt_lib(
  TARGET aemu-ui-qt-base
  ALIAS emulator-libui LICENSE Apache-2.0
  INCLUDES
  src
  SRC android/skin/EmulatorSkin.cpp android/skin/qt/QtLogger.cpp
      android/skin/qt/QtLooper.cpp android/skin/qt/QtLooperImpl.h
  DEPS android-emu-agents
       android-emu-avd
       android-emu-base
       android-emu-base-headers
       android-emu-crashreport
       android-emu-files
       Qt${QT_VERSION_MAJOR}::Core
       Qt${QT_VERSION_MAJOR}::Gui
       Qt${QT_VERSION_MAJOR}::Svg
       ui::widgets)

android_qt_lib(
  TARGET aemu-ui-qt
  ALIAS emulator-libui LICENSE Apache-2.0
  SRC android/skin/LibuiAgent.cpp
      android/skin/qt/emulator-container.cpp
      android/skin/qt/emulator-overlay.cpp
      android/skin/qt/emulator-qt-window.cpp
      android/skin/qt/modavd-keymap.cpp
      android/skin/qt/event-qt.cpp
      android/skin/qt/extended-window.cpp
      android/skin/qt/extended.ui
      android/skin/qt/FramelessDetector.cpp
      android/skin/qt/guest-screen-image.cpp
      android/skin/qt/GlassesStatusOverlay.cpp
      android/skin/qt/init-qt.cpp
      android/skin/qt/lean-display-rotation.cpp
      android/skin/qt/lean-rotate.cpp
      android/skin/qt/lean-title-bar.cpp
      android/skin/qt/lean-volume.cpp
      android/skin/qt/left-hand-dialog.cpp
      android/skin/qt/left-hand-dialog.ui
      android/skin/qt/ModalOverlay.cpp
      android/skin/qt/modavd-keymap-capture.cpp
      android/skin/qt/modavd-keymap-editor.cpp
      android/skin/qt/modavd-keymap-macro-panel.cpp
      android/skin/qt/modavd-keymap-save.cpp
      android/skin/qt/modavd-keymap-style.cpp
      android/skin/qt/mouse-event-handler.cpp
      android/skin/qt/multi-display-widget.cpp
      android/skin/qt/native-event-filter-factory.cpp
      android/skin/qt/native-keyboard-event-handler.cpp
      android/skin/qt/OverlayMessageCenter.cpp
      android/skin/qt/posture-selection-dialog.cpp
      android/skin/qt/postureselectiondialog.ui
      android/skin/qt/qt-keycode.cpp
      android/skin/qt/resizable-dialog.cpp
      android/skin/qt/resizable-dialog.ui
      android/skin/qt/resources.qrc
      android/skin/qt/right-hand-dialog.cpp
      android/skin/qt/right-hand-dialog.ui
      android/skin/qt/screen-mask.cpp
      android/skin/qt/SharedMemoryRenderer.cpp
      android/skin/qt/static_resources.qrc
      android/skin/qt/stylesheet.cpp
      android/skin/qt/surface-qt.cpp
      android/skin/qt/tool-window.cpp
      android/skin/qt/tools.ui
      android/skin/qt/touchpad-window.cpp
      android/skin/qt/virtualscene-control-window.cpp
      android/skin/qt/virtualscene-controls.ui
      android/skin/qt/virtualscene-info-dialog.ui
      android/skin/qt/VirtualSceneInfoDialog.cpp
      android/skin/qt/winsys-qt.cpp
      android/skin/qt/xr-environment-mode-dialog.cpp
      android/skin/qt/xr-environment-mode-dialog.ui
      android/skin/qt/xr-input-mode-dialog.cpp
      android/skin/qt/xr-input-mode-dialog.ui
      android/window-agent-impl.cpp
  DEPS aemu-ui-car-property-utils
       aemu-ui-headless # Yes! The QT ui depends on the headless one..
       aemu-ui-lean-window
       aemu-ui-qt-base
       aemu-ui-safe-shutdown
       aemu::recording
       android-emu
       android-emu-base
       android-emu-check-impl
       android-emu-curl
       android-emu-location
       android-emu-protobuf
       android-grpc-client
       android-hw-config
       emulator_controller-service-client
       ext-page-battery
       ext-page-bugreport
       ext-page-camera
       ext-page-car
       ext-page-cellular
       ext-page-display
       ext-page-dpad
       ext-page-finger
       ext-page-google-play
       ext-page-help
       ext-page-keyboard
       ext-page-location-ui
       ext-page-microphone
       ext-page-recording
       ext-page-rotary
       ext-page-sensor-replay
       ext-page-settings
       ext-page-snapshot
       ext-page-telephony
       ext-page-tv-remote
       FFMPEG::FFMPEG
       protobuf::libprotobuf
       qemu-host-common-headers
       Qt${QT_VERSION_MAJOR}::Core
       Qt${QT_VERSION_MAJOR}::Gui
       Qt${QT_VERSION_MAJOR}::Svg
       ui-frame-scaler
       ui-shared-stream
       ui-shared-stream
       ui::common
       ui::gl-qt-bridge
       ui::widgets
       webrtc-yuv
       zlib)

if(DARWIN_X86_64 OR DARWIN_AARCH64)
  target_sources(aemu-ui-qt
                 PRIVATE src/android/skin/qt/mac-native-event-filter.mm)

  target_link_libraries(aemu-ui-qt PRIVATE "-framework Carbon")
endif()

if(WINDOWS_MSVC_X86_64)
  target_sources(
    aemu-ui-qt PRIVATE src/android/skin/qt/next-panel.cpp
                       src/android/skin/qt/next-panel.h
                       src/android/skin/qt/next-title-bar.cpp
                       src/android/skin/qt/next-title-bar.h
                       src/android/skin/qt/next-volume.cpp
                       src/android/skin/qt/next-volume.h
                       src/android/skin/qt/windows-boot-cover.cpp
                       src/android/skin/qt/windows-boot-cover.h
                       src/android/skin/qt/windows-gpu-picture.cpp
                       src/android/skin/qt/windows-gpu-picture.h
                       src/android/skin/qt/windows-gpu-picture-shaders.h
                       src/android/skin/qt/windows-lean-frame.cpp
                       src/android/skin/qt/windows-lean-frame.h
                       src/android/skin/qt/windows-native-window.cpp
                       src/android/skin/qt/windows-native-window.h
                       src/android/skin/qt/windows-seen-watch.cpp
                       src/android/skin/qt/windows-seen-watch.h)
  target_link_libraries(aemu-ui-qt PUBLIC dirent-win32)

  # Target specific compiler flags for windows, since we include FFMPEG C
  # sources from C++ we need to make sure this flag is set for c++ sources.
  target_compile_options(
    aemu-ui-qt PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wno-literal-suffix>")
endif()
android_target_link_libraries(aemu-ui-qt linux PRIVATE -lX11)
android_target_link_libraries(aemu-ui-qt linux-aarch64 PRIVATE -lX11 -lXau
                                                               ${QT5_LINK_PATH})

if(NOT BUILDING_FOR_AARCH64)
  target_compile_definitions(aemu-ui-qt PRIVATE USE_MMX=1)
  target_compile_options(aemu-ui-qt PRIVATE "-mmmx")
endif()

if(QT_VERSION_MAJOR EQUAL 6)
  target_link_libraries(aemu-ui-qt PRIVATE Qt${QT_VERSION_MAJOR}::SvgWidgets)
endif()

# Linux compiler settings
android_target_compile_options(
  aemu-ui-qt linux-x86_64
  PRIVATE "-Wno-reserved-user-defined-literal" "-Wno-pointer-bool-conversion"
          "-Wno-deprecated-declarations" "-Wno-inconsistent-missing-override"
          "-Wno-return-type-c-linkage" "-Wno-invalid-constexpr")

android_add_library(
  TARGET ui-shared-stream
  LICENSE Apache-2.0
  SOURCE_DIR
  src
  INCLUDES
  src
  SRC android/skin/qt/SharedStreamEmulator.cpp
  DEPS android-emu-agents android-emu-base-headers android-emu-base-memory
       android-grpc-client android-hw-config emulator_controller-service-client)

android_add_test(
  TARGET ui-shared-stream_unittest
  SOURCE_DIR test
  SRC SharedStreamEmulatorTest.cpp
  DEPS android-emu-base
       android-emu-base-headers
       android-emu-base-memory
       android-grpc-client
       emulator_controller-service-client
       gmock_main
       ui-shared-stream)

target_include_directories(ui-shared-stream_unittest PRIVATE src test)

# Scales the guest screen for fishtank's window (see frame-scaler.h). No Qt in it, so
# it has a plain gtest.
android_add_library(
  TARGET ui-frame-scaler
  LICENSE Apache-2.0
  SOURCE_DIR
  src
  INCLUDES
  src
  SRC android/skin/qt/frame-scaler.cpp
  DEPS webrtc-yuv)

android_add_test(
  TARGET ui-frame-scaler_unittest
  SOURCE_DIR test
  SRC FrameScalerTest.cpp
  DEPS gmock_main ui-frame-scaler webrtc-yuv)

target_include_directories(ui-frame-scaler_unittest PRIVATE src test)

# Shared native host display path: FSR/XeSS swapchains, never game hooks.
if(WIN32)
  android_license(TARGET dxgi LIBNAME None SPDX None LICENSE None LOCAL None)
  target_sources(aemu-ui-qt PRIVATE
    src/android/skin/qt/host-native-frame-window.cpp
    src/android/skin/qt/host-native-frame-window.h
    src/android/skin/qt/latest-frame-mailbox.h)
  if(MSVC)
    set_source_files_properties(src/android/skin/qt/host-native-frame-window.cpp
      PROPERTIES COMPILE_OPTIONS "/EHsc;/U_HAS_EXCEPTIONS;/U_NO_EXCEPTIONS")
  endif()
endif()
# Optional official AMD FSR frame-generation runtime. Source includes headers
# from the explicitly supplied public SDK, never vendors DLLs or guesses a version.
if(WIN32)
  set(MODAVD_HOST_FRAMEGEN_FSR_SDK_ROOT "" CACHE PATH
      "AMD FSR SDK 2.4.0 root or Kits/FidelityFX directory (optional)")
  if(MODAVD_HOST_FRAMEGEN_FSR_SDK_ROOT)
    set(_modavd_fsr_kit "${MODAVD_HOST_FRAMEGEN_FSR_SDK_ROOT}")
    if(EXISTS "${_modavd_fsr_kit}/Kits/FidelityFX/api/include/ffx_api.h")
      set(_modavd_fsr_kit "${_modavd_fsr_kit}/Kits/FidelityFX")
    endif()
    if(EXISTS "${_modavd_fsr_kit}/api/include/ffx_api.h" AND
       EXISTS "${_modavd_fsr_kit}/api/include/dx12/ffx_api_dx12.h" AND
       EXISTS "${_modavd_fsr_kit}/framegeneration/include/ffx_framegeneration.h")
      target_sources(aemu-ui-qt PRIVATE
        src/android/skin/qt/fsr-swapchain.cpp
        src/android/skin/qt/fsr-swapchain.h
        src/android/skin/qt/fsr-split-presenter.cpp
        src/android/skin/qt/fsr-split-presenter.h
        src/android/skin/qt/host-fg-frame-ring.h)
      target_include_directories(aemu-ui-qt PRIVATE
        "${_modavd_fsr_kit}/api/include"
        "${_modavd_fsr_kit}/framegeneration/include")
      target_compile_definitions(aemu-ui-qt PRIVATE MODAVD_HOST_FRAMEGEN_FSR=1)
      # Host FSR1 spatial super-resolution, independent of frame generation.
      # Build official EASU and RCAS shader logic from the same public SDK.
      find_program(MODAVD_HOST_SUPER_RESOLUTION_DXC NAMES dxc
        HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64")
      set(_modavd_sr_core "${_modavd_fsr_kit}/api/internal/gpu")
      set(_modavd_sr_fsr1 "${_modavd_fsr_kit}/upscalers/fsr3/include/gpu/fsr1")
      if(MODAVD_HOST_SUPER_RESOLUTION_DXC AND EXISTS "${_modavd_sr_core}/ffx_core.h" AND EXISTS "${_modavd_sr_fsr1}/ffx_fsr1.h")
        set(_modavd_sr_out "${CMAKE_CURRENT_BINARY_DIR}/host-fsr1")
        set(_modavd_sr_shader "${CMAKE_CURRENT_SOURCE_DIR}/src/android/skin/qt/host-fsr1-spatial.hlsl")
        file(GLOB _modavd_sr_core_headers "${_modavd_sr_core}/*.h")
        add_custom_command(OUTPUT "${_modavd_sr_out}/host-fsr1-easu.h" "${_modavd_sr_out}/host-fsr1-rcas.h"
          COMMAND "${CMAKE_COMMAND}" -E make_directory "${_modavd_sr_out}"
          COMMAND "${MODAVD_HOST_SUPER_RESOLUTION_DXC}" -T cs_6_0 -E Easu -O3 -I "${_modavd_sr_core}" -I "${_modavd_sr_fsr1}" -Fh "${_modavd_sr_out}/host-fsr1-easu.h" -Vn kHostFsr1Easu "${_modavd_sr_shader}"
          COMMAND "${MODAVD_HOST_SUPER_RESOLUTION_DXC}" -T cs_6_0 -E Rcas -O3 -I "${_modavd_sr_core}" -I "${_modavd_sr_fsr1}" -Fh "${_modavd_sr_out}/host-fsr1-rcas.h" -Vn kHostFsr1Rcas "${_modavd_sr_shader}"
          DEPENDS "${_modavd_sr_shader}" "${_modavd_sr_fsr1}/ffx_fsr1.h" ${_modavd_sr_core_headers}
          VERBATIM)
        target_sources(aemu-ui-qt PRIVATE src/android/skin/qt/host-fsr1-spatial.cpp src/android/skin/qt/host-fsr1-spatial.h
          "${_modavd_sr_out}/host-fsr1-easu.h" "${_modavd_sr_out}/host-fsr1-rcas.h")
        set_property(SOURCE src/android/skin/qt/host-fsr1-spatial.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${_modavd_sr_out}")
        set_property(SOURCE src/android/skin/qt/host-native-frame-window.cpp
          src/android/skin/qt/fsr-split-presenter.cpp
          src/android/skin/qt/dlss-host-presenter.cpp APPEND PROPERTY COMPILE_DEFINITIONS MODAVD_HOST_SUPER_RESOLUTION=1)
        if(MSVC)
          set_source_files_properties(src/android/skin/qt/host-fsr1-spatial.cpp
            PROPERTIES COMPILE_OPTIONS "/EHsc;/U_HAS_EXCEPTIONS;/U_NO_EXCEPTIONS")
        endif()
      else()
        message(WARNING "Host FSR1: shader compiler or official headers unavailable")
      endif()

      target_link_libraries(aemu-ui-qt PRIVATE dxgi)
      if(MSVC)
        # Providers catch failures internally. Limit C++ exceptions to provider TUs.
        set_source_files_properties(src/android/skin/qt/fsr-swapchain.cpp
            src/android/skin/qt/fsr-split-presenter.cpp
            PROPERTIES COMPILE_OPTIONS "/EHsc;/U_HAS_EXCEPTIONS;/U_NO_EXCEPTIONS")
      endif()
    else()
      message(WARNING "Host FSR: SDK 2.4.0 headers not found; FSR request will pass originals")
    endif()
  endif()
endif()

# Optional Intel XeSS host-window presentation. Runtime is loaded from the window directory.
if(WIN32)
  set(MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT "" CACHE PATH "Intel XeSS SDK root (optional)")
  if(NOT MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT AND DEFINED ENV{MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT})
    set(MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT "$ENV{MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT}")
  endif()
  if(EXISTS "${MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT}/inc/xess_fg/xefg_swapchain_d3d12.h"
      AND EXISTS "${MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT}/inc/xell/xell_d3d12.h")
    target_include_directories(aemu-ui-qt PRIVATE
      "${MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT}/inc/xess_fg"
      "${MODAVD_HOST_FRAMEGEN_XESS_SDK_ROOT}/inc/xell")
    target_compile_definitions(aemu-ui-qt PRIVATE MODAVD_HOST_FRAMEGEN_XESS=1)
    target_link_libraries(aemu-ui-qt PRIVATE dxgi)
  endif()
endif()

# Optional NVIDIA Streamline DLSS-G, loaded from an isolated signed runtime directory.
if(WIN32)
  set(MODAVD_HOST_FRAMEGEN_DLSS_SDK_ROOT "" CACHE PATH "NVIDIA Streamline SDK root (optional)")
  if(EXISTS "${MODAVD_HOST_FRAMEGEN_DLSS_SDK_ROOT}/include/sl_dlss_g.h")
    target_sources(aemu-ui-qt PRIVATE
      src/android/skin/qt/dlss-host-presenter.cpp
      src/android/skin/qt/dlss-host-presenter.h)
    if(EXISTS "${MODAVD_HOST_FRAMEGEN_DLSS_SDK_ROOT}/include/sl_dlss.h")
      target_sources(aemu-ui-qt PRIVATE src/android/skin/qt/host-dlss-sr.cpp src/android/skin/qt/host-dlss-sr.h)
      set(MODAVD_CAPTURE_V4_INCLUDE_DIR "" CACHE PATH "Pinned gfxstream directory containing the shared capture-v4-wire.h")
      if(MODAVD_CAPTURE_V4_INCLUDE_DIR)
        if(NOT EXISTS "${MODAVD_CAPTURE_V4_INCLUDE_DIR}/capture-v4-wire.h")
          message(FATAL_ERROR "MODAVD_CAPTURE_V4_INCLUDE_DIR must name the verified shared wire headers")
        endif()
        find_program(MODAVD_HOST_OPTICAL_FLOW_DXC NAMES dxc
          HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64")
        if(NOT MODAVD_HOST_OPTICAL_FLOW_DXC)
          message(FATAL_ERROR "dxc.exe is required to compile host optical flow CS 6_0 shaders")
        endif()
        set(_modavd_of_out "${CMAKE_CURRENT_BINARY_DIR}/host-of")
        set(_modavd_of_upsample "${CMAKE_CURRENT_SOURCE_DIR}/src/android/skin/qt/upsample_mvec.hlsl")
        set(_modavd_of_fallback "${CMAKE_CURRENT_SOURCE_DIR}/src/android/skin/qt/of_fallback.hlsl")
        add_custom_command(
          OUTPUT "${_modavd_of_out}/upsample_clear_cs.h"
                 "${_modavd_of_out}/upsample_prep_cs.h"
                 "${_modavd_of_out}/upsample_mvec_cs.h"
                 "${_modavd_of_out}/of_build_luma_cs.h"
                 "${_modavd_of_out}/of_downsample_cs.h"
                 "${_modavd_of_out}/of_match_cs.h"
                 "${_modavd_of_out}/of_fallback_upsample_cs.h"
          COMMAND "${CMAKE_COMMAND}" -E make_directory "${_modavd_of_out}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E ClearStats -O3 -Fh "${_modavd_of_out}/upsample_clear_cs.h" -Vn kUpsampleClearCs "${_modavd_of_upsample}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E PrepLuma -O3 -Fh "${_modavd_of_out}/upsample_prep_cs.h" -Vn kUpsamplePrepCs "${_modavd_of_upsample}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E UpsampleMvec -O3 -Fh "${_modavd_of_out}/upsample_mvec_cs.h" -Vn kUpsampleMvecCs "${_modavd_of_upsample}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E BuildLumaPair -O3 -Fh "${_modavd_of_out}/of_build_luma_cs.h" -Vn kOfBuildLumaCs "${_modavd_of_fallback}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E Downsample2x -O3 -Fh "${_modavd_of_out}/of_downsample_cs.h" -Vn kOfDownsampleCs "${_modavd_of_fallback}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E MatchBlock -O3 -Fh "${_modavd_of_out}/of_match_cs.h" -Vn kOfMatchCs "${_modavd_of_fallback}"
          COMMAND "${MODAVD_HOST_OPTICAL_FLOW_DXC}" -T cs_6_0 -E FallbackUpsample -O3 -Fh "${_modavd_of_out}/of_fallback_upsample_cs.h" -Vn kOfFallbackUpsampleCs "${_modavd_of_fallback}"
          DEPENDS "${_modavd_of_upsample}" "${_modavd_of_fallback}"
          VERBATIM)
        target_sources(aemu-ui-qt PRIVATE
          src/android/skin/qt/host-optical-flow.cpp
          src/android/skin/qt/host-optical-flow.h
          src/android/skin/qt/host-v4-constants.h
          src/android/skin/qt/capture-v4-frame.h
          "${_modavd_of_out}/upsample_clear_cs.h"
          "${_modavd_of_out}/upsample_prep_cs.h"
          "${_modavd_of_out}/upsample_mvec_cs.h"
          "${_modavd_of_out}/of_build_luma_cs.h"
          "${_modavd_of_out}/of_downsample_cs.h"
          "${_modavd_of_out}/of_match_cs.h"
          "${_modavd_of_out}/of_fallback_upsample_cs.h")
        set_property(SOURCE src/android/skin/qt/host-optical-flow.cpp APPEND PROPERTY INCLUDE_DIRECTORIES
          "${_modavd_of_out}"
          "${ANDROID_QEMU2_TOP_DIR}/../../hardware/google/gfxstream/third_party/vulkan/include")
        target_include_directories(aemu-ui-qt PRIVATE "${MODAVD_CAPTURE_V4_INCLUDE_DIR}")
        target_compile_definitions(aemu-ui-qt PRIVATE MODAVD_CAPTURE_V4_PROTOCOL=1)
        if(MSVC)
          set_source_files_properties(src/android/skin/qt/host-optical-flow.cpp
            PROPERTIES COMPILE_OPTIONS "/EHsc;/U_HAS_EXCEPTIONS;/U_NO_EXCEPTIONS")
        endif()
      endif()
      # Production renderer input consumer shares the normal official SDK build.
      # No independent experimental build or runtime switch.
      target_sources(aemu-ui-qt PRIVATE
        src/android/skin/qt/explicit-render-dlss-consumer.cpp
        src/android/skin/qt/explicit-render-dlss-consumer.h
        src/android/skin/qt/explicit-render-input-contract.h)
      set_property(SOURCE src/android/skin/qt/explicit-render-dlss-consumer.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${MODAVD_HOST_FRAMEGEN_DLSS_SDK_ROOT}/include")
      set_property(SOURCE src/android/skin/qt/host-dlss-sr.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${MODAVD_HOST_FRAMEGEN_DLSS_SDK_ROOT}/include")
      set_property(SOURCE src/android/skin/qt/dlss-host-presenter.cpp APPEND PROPERTY COMPILE_DEFINITIONS MODAVD_HOST_DLSS_SR=1)
      if(MSVC)
        set_source_files_properties(src/android/skin/qt/host-dlss-sr.cpp src/android/skin/qt/explicit-render-dlss-consumer.cpp PROPERTIES COMPILE_OPTIONS "/EHsc;/U_HAS_EXCEPTIONS;/U_NO_EXCEPTIONS")
      endif()
    endif()
    set_property(SOURCE src/android/skin/qt/host-native-frame-window.cpp APPEND PROPERTY COMPILE_DEFINITIONS MODAVD_HOST_FRAMEGEN_DLSS=1)
    set_property(SOURCE src/android/skin/qt/dlss-host-presenter.cpp PROPERTY INCLUDE_DIRECTORIES "${MODAVD_HOST_FRAMEGEN_DLSS_SDK_ROOT}/include")
    if(MSVC)
      set_source_files_properties(src/android/skin/qt/dlss-host-presenter.cpp
        PROPERTIES COMPILE_OPTIONS "/EHsc;/U_HAS_EXCEPTIONS;/U_NO_EXCEPTIONS")
    endif()
    target_link_libraries(aemu-ui-qt PRIVATE dxgi)
  endif()
endif()
