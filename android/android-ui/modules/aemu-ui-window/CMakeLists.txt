# ModAVD#58: the window title and the lean window's frame arithmetic, without a
# windowing system, so that they can be tested on their own.
android_add_library(
  TARGET aemu-ui-lean-window
  LICENSE Apache-2.0
  SOURCE_DIR src
  INCLUDES include
  SRC android/initial-window-scale.c android/instance-window-title.c
      android/lean-title-bar-logic.cpp android/lean-window-frame.cpp
      android/next-title-bar-logic.cpp)

android_add_test(
  TARGET aemu-ui-lean-window_unittests
  SOURCE_DIR test
  SRC android/initial-window-scale_unittest.cpp
      android/instance-window-title_unittest.cpp
      android/lean-title-bar-logic_unittest.cpp
      android/lean-window-frame_unittest.cpp
      android/window-seen_unittest.cpp
      android/wheel-finger_unittest.cpp
  DEPS aemu-ui-lean-window gmock_main)

# ModAVD#64: the safe shutdown, without a windowing system either: the lean
# window and the headless emulator both run it.
android_add_library(
  TARGET aemu-ui-safe-shutdown
  LICENSE Apache-2.0
  SOURCE_DIR src
  INCLUDES include
  SRC android/guest-control-request.cpp android/safe-shutdown.cpp
  DEPS android-emu-adb-interface android-emu-base android-emu-base-headers
       android-emu-utils)

android_add_test(
  TARGET aemu-ui-safe-shutdown_unittests
  SOURCE_DIR test
  SRC android/decoupled-exit-policy_unittest.cpp
      android/safe-shutdown_unittest.cpp
  DEPS aemu-ui-safe-shutdown
       android-emu-adb-interface
       android-emu-agents
       android-emu-avd
       android-emu-base
       android-emu-base-headers
       android-emu-cmdline
       android-emu-files
       android-emu-utils
       android-hw-config
       android-net
       crypto
       gmock_main
       ssl)

android_qt_lib(
  TARGET aemu-ui-window
  # SHARED
  ALIAS ui::window
  SRC android/emulator-environment.cpp android/emulator-window.c android/main-common-ui.c android/resource.c
      android/skin/ui.c android/skin/user-config.c android/skin/window.c
  DEPS aemu-gl-init
       aemu-ui-lean-window
       aemu-gl-init
       aemu-recording
       android-emu-agents
       android-emu-avd
       android-emu-base
       android-emu-base-headers
       android-emu-cmdline
       android-emu-files
       android-emu-metrics
       android-emu-sockets
       android-emu-utils
       virtual_environment_renderer
       qemu-host-common-headers
       png
       gfxstream_glm_headers
       webrtc-yuv
       ui::common)

target_compile_definitions(aemu-ui-window PRIVATE "-D_LIBCPP_VERSION=__GLIBCPP__")

target_include_directories(
  aemu-ui-window
  PRIVATE
    src
    # Fix this dependency once those libs have been sliced.
    ${ANDROID_QEMU2_TOP_DIR}/android/android-emu
    # use ui::gl-bridge once the cycles have been broken.
    # ../aemu-gl-bridge/include
    # TODO(jansene): We actually have a hard dependency on qemu-glue as there
    # are a lot of externs that are actually defined in qemu2-glue. this has to
    # be sorted out,
    ${ANDROID_QEMU2_TOP_DIR}/android-qemu2-glue/config/${ANDROID_TARGET_TAG}
  PUBLIC include)
