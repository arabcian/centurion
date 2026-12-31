cmake_minimum_required(VERSION 3.19)
# One version for the GUI and every crate: [workspace.package] version in ../Cargo.toml.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../Cargo.toml" _ws_version REGEX "^version = \"[0-9.]+\"")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" CENTURION_WS_VERSION "${_ws_version}")
if(NOT CENTURION_WS_VERSION)
    message(FATAL_ERROR "could not read the workspace version from ../Cargo.toml")
endif()
project(centurion VERSION ${CENTURION_WS_VERSION} LANGUAGES CXX)

# AddressSanitizer + UndefinedBehaviorSanitizer for test builds (CI): set before any target exists
# so the app and every test binary get it.
option(CENTURION_SANITIZE "Build with -fsanitize=address,undefined" OFF)
if(CENTURION_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined)
endif()

# `cmake --build <dir> --target clang-tidy`: lints src/*.cpp with the checks in ../.clang-tidy.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_program(CENTURION_RUN_CLANG_TIDY NAMES run-clang-tidy)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network Svg DBus)
# Qt Linguist (lrelease) compiles the translations into the executable. Optional: without it the
# program builds in English only.
find_package(Qt6 6.4 OPTIONAL_COMPONENTS LinguistTools)
find_package(Qt6Multimedia 6.8 QUIET)
if(TARGET Qt6::Multimedia)
    # Let CMake handle Qt's transitive include paths and filter implicit compiler paths.
    set_property(SOURCE src/reactivelighting.cpp APPEND PROPERTY COMPILE_DEFINITIONS CENTURION_SCREEN_CAPTURE)
endif()

# Where the root helpers live. Must match the polkit exec.path annotations.
set(CENTURION_HELPER_DIR "/usr/libexec/centurion" CACHE PATH "Installed root helper directory")

set(CENTURION_GUI_SOURCES
    src/combopopupdefer.h src/dialogsizes.h src/dialoglook.h src/presetstorage.h
    src/simulation.cpp   src/simulation.h
    src/simulation_shell.cpp src/simulation_shell.h src/simulationguard.h
    src/refreshrate.h src/telemetrycache.h src/sensorincarnation.h src/telemetrybroker.h src/telemetryservice.cpp src/telemetryservice.h
    src/mainwindow.cpp   src/mainwindow.h
    src/crashlog.cpp     src/crashlog.h
    src/shell.cpp        src/shell.h
    src/dials.h src/pageparts.h src/steadybar.h src/tablefit.h src/homeparts.h src/sceneflow.h src/keylight.h src/healthboard.h src/tunerail.h src/wraprow.h src/foldgrid.h
    src/uinavigator.cpp  src/uinavigator.h src/navigationtargets.h
    src/theme.cpp        src/theme.h
    src/privileged.cpp   src/privileged.h src/operationevents.h
    src/sysadmin.cpp     src/sysadmin.h
    src/configpage.cpp   src/configpage.h   src/sysctltips.h
    src/pipewireconfig.cpp src/pipewireconfig.h
    src/panelcontrols.cpp src/panelcontrols.h
    src/platformprofile.cpp src/platformprofile.h
    src/sysinfo.cpp      src/sysinfo.h
    src/hometab.cpp      src/hometab.h src/onscreen.h src/themepicker.h
    src/fancurvedialog.cpp src/fancurvedialog.h
    src/memorydialog.cpp src/memorydialog.h
    src/bootlogodialog.cpp src/bootlogodialog.h
    src/deviceinfodialog.cpp src/deviceinfodialog.h
    src/fwattrtab.cpp    src/fwattrtab.h src/limitrow.h
    src/ryzentab.cpp     src/ryzentab.h src/cpuinventoryview.h src/ryzenadvanced.cpp src/ryzenadvanced.h
    src/smutelemetrytab.cpp src/smutelemetrytab.h src/telemetryreadout.h src/glyphs.h
    src/smulayout.cpp src/smulayout.h
    src/livetiles.cpp src/livetiles.h
    src/quickpanel.cpp src/quickpanel.h
    src/traymenu.cpp src/traymenu.h
    src/traypopup.cpp src/traypopup.h
    src/cosearchdialog.cpp src/cosearchdialog.h
    src/costrategy.cpp src/costrategy.h src/cotestpreset.cpp src/cotestpreset.h
    src/cotestpresetpage.cpp src/cotestpresetpage.h
    src/coevidence.cpp src/coevidence.h
    src/coinsights.cpp src/coinsights.h
    src/inteltab.cpp     src/inteltab.h
    src/vfcurvewidget.cpp src/vfcurvewidget.h
    src/nvidiatab.cpp    src/nvidiatab.h src/curvejournal.h src/curveplan.h
    src/optimizestudio.cpp src/optimizestudio.h src/optimizeviews.cpp src/optimizeparts.h src/knobrow.cpp src/knobrow.h
    src/effectwords.h src/weightgraph.h src/effectadvice.h src/workloadnote.h src/tuneplan.h src/tunehistory.h src/tunerefusal.h src/knobcatalog.h
    src/optimizetab.cpp  src/optimizetab.h src/calibrationdialog.cpp src/calibrationdialog.h src/calibrationplan.h src/calibrationreportpage.cpp src/calibrationreportpage.h src/calibrationcharts.h src/calibrationreportmodel.h src/autotunehistory.h src/tuningsemantic.h src/frametimepair.h
    src/optimization_translation_sources.cpp
    src/autotunereport.cpp src/autotunereport.h
    src/insights.cpp src/insights.h
    src/runtimedeps.cpp src/runtimedeps.h
    src/int64spinbox.cpp src/int64spinbox.h
    src/tray.cpp         src/tray.h
    src/scenes.cpp       src/scenes.h src/scenepolicy.h
    src/scenestab.cpp    src/scenestab.h
    src/scenechecks.cpp  src/scenechecks.h
    src/scenerulesdialog.cpp src/scenerulesdialog.h
    src/sceneoptionsdialog.cpp src/sceneoptionsdialog.h
    src/bootadvisor.cpp  src/bootadvisor.h
    src/bundle.cpp       src/bundle.h
    src/lighting.cpp     src/lighting.h
    src/lightingaccess.cpp src/lightingaccess.h
    src/reactivelighting.cpp src/reactivelighting.h src/soundoutput.cpp src/soundoutput.h src/syncdialog.cpp src/syncdialog.h src/lightingframes.cpp src/screeneffects.cpp src/screeneffects.h src/screenpicture.h src/lightingframes.h src/soundeffects.cpp src/soundeffects.h src/soundear.h src/beattracker.h src/unevenbeat.h
    src/soundsource.cpp src/soundsource.h src/soundring.h src/roomgate.h src/pipewiresound.h src/songwatch.cpp src/songwatch.h
    src/lightingsources.cpp src/lightingsources.h src/lampcanvas.cpp src/lampcanvas.h
    src/resourcereactive.cpp src/resourcereactive.h src/lightingpages.cpp src/lightingpages.h
    src/screenportal.cpp src/screenportal.h
    src/canvasviewport.h src/lightingpreview.h src/lightingfit.h src/keygroups.h src/zone4canvas.h src/lightingtab.cpp  src/lightingtab.h
    src/zone4tab.cpp     src/zone4tab.h
    src/kblayout.cpp     src/kblayout.h
    src/amdgpu.cpp       src/amdgpu.h
    src/amdgputab.cpp    src/amdgputab.h
    src/healthtab.cpp    src/healthtab.h
    src/monitorstatus.cpp src/monitorstatus.h
    src/healthsampler.cpp src/healthsampler.h
    src/runtimehealth.cpp src/runtimehealth.h src/dimmtemperatures.h
    src/systeminfo.cpp   src/systeminfo.h   src/systeminfopage.cpp src/systeminfopage.h
    src/overviewpage.cpp src/overviewpage.h
    src/reportpreview.cpp src/reportpreview.h
    src/userhelper.cpp   src/userhelper.h
    src/unlock.cpp       src/unlock.h
    src/pindialog.cpp    src/pindialog.h
    src/dgpuusage.cpp    src/dgpuusage.h
    src/bootpage.cpp     src/bootpage.h
    src/nvregdialog.cpp  src/nvregdialog.h
    src/systools.cpp     src/systools.h
    src/diagnostictools.cpp src/diagnostictools.h
    src/healthevidence.cpp src/healthevidence.h
    src/advanceddiagnostics.cpp src/advanceddiagnostics.h
    src/diagnosticspage.cpp src/diagnosticspage.h
    src/advancedhealth.cpp src/advancedhealth.h
    src/healthcenter.cpp src/healthcenter.h src/healthcenter_p.h src/healthcenter_incidents.cpp src/healthcenter_power.cpp src/healthcenter_system.cpp
    src/diagreport.cpp   src/diagreport.h
    src/diagreportview.cpp src/diagreportview.h
    src/diagnostichistoryview.cpp src/diagnostichistoryview.h src/diagnostichistory.h src/diagnostichistorydata.h
    src/toolcatalog.cpp  src/toolcatalog.h
    src/diagsources.cpp  src/diagsources.h
    src/evidencereports.cpp src/evidencereports.h
    src/componentreports.cpp src/componentreports.h
    src/systemdiagnostics.cpp src/systemdiagnostics.h
    src/testingpage.cpp src/testingpage.h src/testingmodel.cpp src/testingmodel.h
    src/testingpresets.cpp src/testingpresets.h src/pcihardware.cpp src/pcihardware.h
    src/testingknobdialog.cpp src/testingknobdialog.h src/testingexperiment.cpp src/testingexperiment.h src/nvmeload.cpp src/nvmeload.h src/helperstream.cpp src/helperstream.h src/limitwatch.cpp src/limitwatch.h
    src/testingsampler.cpp src/testingsampler.h src/nvml.h src/acdrain.h
    src/distroprofile.cpp src/distroprofile.h
    src/eventinfo.cpp    src/eventinfo.h
    src/klogpage.cpp     src/klogpage.h
    src/consolelog.cpp   src/consolelog.h src/childsession.h src/perfprobe.h src/helperdrain.h
    src/consolepage.cpp  src/consolepage.h
    src/klogview.cpp     src/klogview.h
    src/notifyprefs.cpp  src/notifyprefs.h
    src/notifydialog.cpp src/notifydialog.h
    src/batteryadvice.cpp src/batteryadvice.h
    src/charts.cpp       src/charts.h src/chartaxis.h
    src/dgpupage.cpp     src/dgpupage.h
    src/netpage.cpp      src/netpage.h src/blacklistmodel.h
    src/wifichannelview.cpp src/wifichannelview.h src/wifichannels.h
    src/blocklog.cpp     src/blocklog.h
    src/netfirewall.cpp  src/netfirewall.h
    src/netlookup.cpp    src/netlookup.h
    src/netrules.cpp     src/netrules.h src/firewallpreview.h
    src/blocklistsubs.cpp src/blocklistsubs.h
    src/traffic.cpp      src/traffic.h
    src/backuppage.cpp   src/backuppage.h
    src/prewrite.cpp     src/prewrite.h
    src/launcherwatch.cpp src/launcherwatch.h
    src/batterypage.cpp  src/batterypage.h
    src/coolingpage.cpp  src/coolingpage.h
    src/i18n.cpp         src/i18n.h
    src/trialbar.cpp     src/trialbar.h
    src/curvepage.cpp    src/curvepage.h      src/curvevalues.h src/curvefit.h src/coregrid.h src/verdict.h src/cardgrid.h
    src/bootmodel.h src/bootwidgets.cpp src/bootwidgets.h
    src/measurements.cpp src/measurements.h src/measurementviews.cpp src/measurementviews.h
    src/outputtables.cpp src/outputtables.h
    src/memtest.cpp      src/memtest.h
    src/memtestbox.cpp   src/memtestbox.h
    src/gpustress.cpp    src/gpustress.h
    src/gpustressbox.cpp src/gpustressbox.h
    src/curvehistory.cpp src/curvehistory.h
    src/uvevidence.cpp   src/uvevidence.h     src/uvplan.h
    src/undervoltdialog.cpp src/undervoltdialog.h
    src/cpustress.cpp    src/cpustress.h
    src/cpustressbox.cpp src/cpustressbox.h
    src/driftwatch.cpp   src/driftwatch.h src/smudrift.h
    src/smartwatch.cpp   src/smartwatch.h src/smarthistory.cpp src/smarttrend.h
    src/lidwatch.cpp     src/lidwatch.h
    src/acpievents.cpp   src/acpievents.h
    src/smartpage.cpp    src/smartpage.h
    src/sleeppage.cpp    src/sleeppage.h
    src/kernelparamspage.cpp src/kernelparamspage.h src/kernelparamsmodel.h src/incrementalrows.h
    src/sleepadvice.cpp  src/sleepadvice.h
    src/flightrec.cpp    src/flightrec.h
    src/mangohud.cpp     src/mangohud.h
    src/dbusapi.cpp      src/dbusapi.h
    src/shortcuts.cpp    src/shortcuts.h
    src/fanassist.cpp    src/fanassist.h
    src/notify.cpp       src/notify.h
    src/sceneicons.cpp   src/sceneicons.h
    src/firstrunwizard.cpp src/firstrunwizard.h
    src/whatsnew.cpp     src/whatsnew.h
    src/presetapprovals.cpp src/presetapprovals.h
)
add_executable(centurion src/main.cpp ${CENTURION_GUI_SOURCES})
if(CENTURION_RUN_CLANG_TIDY)
    add_custom_target(clang-tidy
        COMMAND ${CENTURION_RUN_CLANG_TIDY} -quiet -p ${CMAKE_BINARY_DIR} "${CMAKE_CURRENT_SOURCE_DIR}/src/.*\\.cpp$"
        COMMENT "clang-tidy (checks: .clang-tidy)" VERBATIM)
    add_dependencies(clang-tidy centurion_autogen)  # moc output must exist before the sources parse
endif()
# Translations: i18n/centurion_<lang>.ts -> :/i18n/centurion_<lang>.qm inside the executable.
# `cmake --build <dir> --target update_translations` refreshes the .ts files from the sources
# (keeps existing translations). Also keep the language list in src/i18n.cpp (AVAILABLE) in step.
if(Qt6LinguistTools_FOUND)
    # Not compressed: Qt reads such a catalogue in place. A compressed one stays unpacked on the heap (2.5 MiB).
    qt_add_translations(centurion TS_FILES i18n/centurion_tr.ts QM_FILES_OUTPUT_VARIABLE CENTURION_QM_FILES)
    qt_add_resources(centurion translations PREFIX /i18n BASE ${CMAKE_CURRENT_BINARY_DIR} OPTIONS --no-compress
        FILES ${CENTURION_QM_FILES})
else()
    message(STATUS "Qt6 LinguistTools not found: building without translations (English only)")
endif()
# Theme glyphs (checkbox tick, spin/combo chevrons), @2x for HiDPI. Compiled
# with qt_add_resources, not AUTORCC: CMake's Makefile generator runs the
# AUTORCC step through /bin/sh without escaping '(' — a checkout under a path
# like "files (1)" failed with a shell syntax error.
qt_add_resources(centurion theme
    PREFIX /theme
    BASE data/theme
    FILES
        data/theme/check.png data/theme/check@2x.png data/theme/check-light.png data/theme/check-light@2x.png
        data/theme/chev-down.png data/theme/chev-down@2x.png
        data/theme/chev-up.png data/theme/chev-up@2x.png
        data/theme/chev-down-off.png data/theme/chev-down-off@2x.png
        data/theme/chev-up-off.png data/theme/chev-up-off@2x.png
        data/theme/chev-right.png data/theme/chev-right@2x.png data/theme/chev-right-off.png data/theme/chev-right-off@2x.png
        data/theme/knob-off.png data/theme/knob-off@2x.png data/theme/knob-on.png data/theme/knob-on@2x.png
        data/theme/knob-mid.png data/theme/knob-mid@2x.png data/theme/knob-off-dim.png data/theme/knob-off-dim@2x.png
        data/theme/knob-on-dim.png data/theme/knob-on-dim@2x.png)
# Display faces of the Experimental interface (static subsets of Saira and Cinzel; SIL OFL 1.1, data/fonts/OFL-*.txt).
qt_add_resources(centurion fonts
    PREFIX /fonts
    BASE data/fonts
    FILES data/fonts/CenturionDisplay.ttf data/fonts/CenturionBrand.ttf)
# What's New page, one per language (whatsnew.cpp picks the UI language's).
qt_add_resources(centurion whatsnew
    PREFIX /whatsnew
    BASE data/whatsnew
    FILES data/whatsnew/whatsnew-en.html data/whatsnew/whatsnew-tr.html)
# App icon: centurion.svg (window, header mark) is also installed to hicolor. The tray has its own simpler drawing,
# and Classic keeps its helmet.
qt_add_resources(centurion appicon
    PREFIX /
    BASE data
    FILES data/centurion.svg data/centurion-tray.svg data/centurion-classic.svg)

set(CENTURION_ISSUES_URL "https://github.com/arabcian/centurion/issues/new" CACHE STRING
    "GitHub 'new issue' URL the unknown-model warning opens")
target_compile_definitions(centurion PRIVATE
    CENTURION_VERSION="${PROJECT_VERSION}"
    CENTURION_ISSUES_URL="${CENTURION_ISSUES_URL}"
    CENTURION_HELPER_DIR="${CENTURION_HELPER_DIR}"
    QT_NO_KEYWORDS)
target_compile_options(centurion PRIVATE -Wall -Wextra -Wpedantic)

# ── Optimization / hardening (driven by install.sh; all optional) ────────────
option(CENTURION_LTO "Link-time optimization" ON)
option(CENTURION_NATIVE "Tune for this CPU (-march=native); binary will not run on older CPUs" OFF)
option(CENTURION_HARDEN "Stack protector, FORTIFY_SOURCE=3, CET, full RELRO, PIE" ON)
set(CENTURION_PGO "" CACHE STRING "Profile-guided optimization: '' | generate | use")
set(CENTURION_PGO_DIR "${CMAKE_BINARY_DIR}/pgo" CACHE PATH "PGO profile directory")

if(CENTURION_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _ipo OUTPUT _ipo_msg LANGUAGES CXX)
    if(_ipo)
        set_property(TARGET centurion PROPERTY INTERPROCEDURAL_OPTIMIZATION ON)
    else()
        message(WARNING "LTO not supported by this toolchain: ${_ipo_msg}")
    endif()
endif()
# Smaller binary / fewer relocations: drop unreferenced sections, link only
# libraries actually used, no PLT indirection for Qt calls.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    # -O3 explicitly: the value must not depend on CMAKE_CXX_FLAGS_RELEASE, which distro
    # toolchain files and CXXFLAGS in the environment are free to change.
    target_compile_options(centurion PRIVATE -O3 -ffunction-sections -fdata-sections -fno-plt)
    target_link_options(centurion PRIVATE -Wl,--gc-sections -Wl,--as-needed -Wl,-O1)
endif()
if(CENTURION_NATIVE)
    target_compile_options(centurion PRIVATE -march=native -mtune=native)
endif()
# Used by the window and by the collector that runs in every session.
add_library(centurion-harden INTERFACE)
if(CENTURION_HARDEN)
    # PIE via -pie on the link only. POSITION_INDEPENDENT_CODE put -fPIE on the link line, and with
    # LTO the final codegen followed it: copy relocations of Qt data (staticMetaObject, ...), which
    # Qt6 does not support -- the GUI crashed in the QApplication constructor. The objects are
    # already -fPIC (Qt6::Core adds it), which a PIE executable accepts.
    target_link_options(centurion-harden INTERFACE -pie)
    target_compile_options(centurion-harden INTERFACE
        -fstack-protector-strong -fstack-clash-protection
        $<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3>)
    include(CheckCXXCompilerFlag)
    # libstdc++ bounds checks (vector/string/array operator[], front/back on empty containers):
    # an out-of-range index aborts instead of corrupting memory. Ignored by other C++ libraries.
    target_compile_definitions(centurion-harden INTERFACE _GLIBCXX_ASSERTIONS)
    # Zero-initialise automatic variables (GCC 12+, clang 16+); skipped where unsupported.
    check_cxx_compiler_flag(-ftrivial-auto-var-init=zero _autoinit)
    if(_autoinit)
        target_compile_options(centurion-harden INTERFACE -ftrivial-auto-var-init=zero)
    endif()
    check_cxx_compiler_flag(-fcf-protection=full _cet)
    if(_cet)
        target_compile_options(centurion-harden INTERFACE -fcf-protection=full)
    endif()
    target_link_options(centurion-harden INTERFACE -Wl,-z,relro,-z,now -Wl,-z,noexecstack)
endif()
# GCC names each .gcda after the *object's full path*, and the instrumented
# and the final build live in different build directories (build-pgo vs
# build): without stripping that prefix the final build looked for files the
# training run never wrote, and -Wno-missing-profile hid that PGO was a no-op.
set(_pgo_prefix "")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 12)
    set(_pgo_prefix "-fprofile-prefix-path=${CMAKE_BINARY_DIR}")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND NOT CENTURION_PGO STREQUAL "")
    message(WARNING "GCC < 12 has no -fprofile-prefix-path: PGO only works if generate and use share one build directory")
endif()
if(CENTURION_PGO STREQUAL "generate")
    target_compile_options(centurion PRIVATE -fprofile-generate=${CENTURION_PGO_DIR} ${_pgo_prefix})
    target_link_options(centurion PRIVATE -fprofile-generate=${CENTURION_PGO_DIR})
elseif(CENTURION_PGO STREQUAL "use")
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(centurion PRIVATE -fprofile-use=${CENTURION_PGO_DIR}/default.profdata -Wno-profile-instr-unprofiled)
    else()
        target_compile_options(centurion PRIVATE -fprofile-use=${CENTURION_PGO_DIR} ${_pgo_prefix} -fprofile-partial-training -Wno-missing-profile
            # moc output lives under each build dir, so its functions' source
            # locations differ between the two builds; GCC then drops the
            # profile for that glue code (harmless) instead of failing.
            -Wno-coverage-mismatch
            # The training run is multithreaded, so racing counter updates can
            # leave the profile flow-inconsistent ("corrupted profile info");
            # let GCC smooth it instead of failing the build.
            -fprofile-correction)
    endif()
elseif(NOT CENTURION_PGO STREQUAL "")
    message(FATAL_ERROR "CENTURION_PGO must be '', 'generate' or 'use'")
endif()
target_link_libraries(centurion PRIVATE centurion-harden Qt6::Widgets Qt6::Network Qt6::Svg Qt6::DBus ${CMAKE_DL_LIBS})
# Per-window placement on Plasma Wayland. Keep X11 and other desktop builds independent of KDE.
find_package(LayerShellQt 6.6 QUIET)
if(TARGET LayerShellQt::Interface)
    target_link_libraries(centurion PRIVATE LayerShellQt::Interface)
    set_property(SOURCE src/quickpanel.cpp src/traypopup.cpp src/scenes.cpp APPEND PROPERTY COMPILE_DEFINITIONS CENTURION_LAYER_SHELL)
endif()
if(TARGET Qt6::Multimedia)
    target_link_libraries(centurion PRIVATE Qt6::Multimedia)
endif()

# Lighting tab key legends from the active XKB layout (TR-Q İ/Ş/Ğ…). Optional:
# without it the keyboard drawing uses fixed US legends.
option(CENTURION_XKB "Key legends from the active keyboard layout (libxkbcommon)" ON)
if(CENTURION_XKB)
    find_package(PkgConfig)
    if(PkgConfig_FOUND)
        pkg_check_modules(XKBCOMMON IMPORTED_TARGET xkbcommon)
    endif()
    if(XKBCOMMON_FOUND)
        target_link_libraries(centurion PRIVATE PkgConfig::XKBCOMMON)
        target_compile_definitions(centurion PRIVATE CENTURION_HAVE_XKB)
        # Asks the Wayland compositor for the layout in use, whatever desktop configured it.
        pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
        if(WAYLAND_CLIENT_FOUND)
            target_link_libraries(centurion PRIVATE PkgConfig::WAYLAND_CLIENT)
            target_compile_definitions(centurion PRIVATE CENTURION_HAVE_WAYLAND)
        else()
            message(STATUS "wayland-client not found: the keyboard layout comes from X11 and the settings files only")
        endif()
    else()
        message(WARNING "libxkbcommon not found: keyboard legends fall back to US")
    endif()
endif()

# Screen color sync on Wayland reads the portal's stream itself. Optional: without it the GUI starts gst-launch-1.0.
option(CENTURION_PIPEWIRE "Read the Wayland screen capture stream with libpipewire" ON)
if(CENTURION_PIPEWIRE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3>=0.3.40)
    endif()
    if(PIPEWIRE_FOUND)
        target_link_libraries(centurion PRIVATE PkgConfig::PIPEWIRE)
        target_compile_definitions(centurion PRIVATE CENTURION_NATIVE_PIPEWIRE)
    else()
        message(STATUS "libpipewire >= 0.3.40 not found: Wayland screen capture needs gst-launch-1.0 at runtime")
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS centurion RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/centurion.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/io.github.arabcian.centurion.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES data/centurion-autostart.desktop DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/xdg/autostart
        RENAME centurion.desktop)
install(FILES data/centurion.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

# HC23 process samples while the user is logged in, with or without the window (Qt Core only, user rights).
add_executable(centurion-health-collector src/healthcollector.cpp src/healthcenter.cpp src/healthcenter_incidents.cpp
    src/healthcenter_power.cpp src/healthcenter_system.cpp src/flightrec.cpp src/diagreport.cpp src/diagsources.cpp
    src/advanceddiagnostics.cpp src/evidencereports.cpp src/componentreports.cpp src/systemdiagnostics.cpp
    src/diagnostictools.cpp src/eventinfo.cpp src/distroprofile.cpp src/sleepadvice.cpp src/coevidence.cpp
    src/costrategy.cpp src/cotestpreset.cpp src/cotestpreset.h src/consolelog.cpp)
target_link_libraries(centurion-health-collector PRIVATE centurion-harden Qt6::Core)
target_compile_definitions(centurion-health-collector PRIVATE QT_NO_KEYWORDS)
target_compile_options(centurion-health-collector PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS centurion-health-collector RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/centurion-health-collector.desktop DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/xdg/autostart)

# GUI unit tests (64-bit editor path). Off by default; ctest runs them.
option(CENTURION_BUILD_TESTS "Build GUI unit tests" OFF)
if(CENTURION_BUILD_TESTS)
    enable_testing()
    add_executable(centurion-smartwatch-test tests/smartwatch_test.cpp src/smartwatch.cpp src/smartwatch.h)
    target_link_libraries(centurion-smartwatch-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-smartwatch-test PRIVATE QT_NO_KEYWORDS CENTURION_SMART_TEST CENTURION_HELPER_DIR="/nonexistent-centurion-test")
    add_test(NAME smartwatch COMMAND centurion-smartwatch-test)
    add_test(NAME smartdaily COMMAND centurion-smartwatch-test --daily)
    add_test(NAME smartgroups COMMAND centurion-smartwatch-test --groups)
    add_test(NAME smartsession COMMAND centurion-smartwatch-test --session)
    add_test(NAME smartcancel COMMAND centurion-smartwatch-test --cancel)
    set_tests_properties(smartwatch smartdaily smartgroups smartsession smartcancel PROPERTIES TIMEOUT 15)
    add_executable(centurion-smarthistory-test tests/smarthistory_test.cpp src/smarthistory.cpp src/diagsources.cpp)
    target_link_libraries(centurion-smarthistory-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-smarthistory-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME smarthistory COMMAND centurion-smarthistory-test)
    add_test(NAME smartfifo COMMAND centurion-smarthistory-test --fifo)
    set_tests_properties(smartfifo PROPERTIES TIMEOUT 5)
    add_executable(centurion-diagnostichistory-test tests/diagnostichistory_test.cpp src/diagreport.cpp src/diagsources.cpp)
    target_link_libraries(centurion-diagnostichistory-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-diagnostichistory-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME diagnostichistory COMMAND centurion-diagnostichistory-test)
    add_executable(centurion-historyio-test tests/historyio_test.cpp src/diagreport.cpp src/diagsources.cpp)
    target_link_libraries(centurion-historyio-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-historyio-test PRIVATE QT_NO_KEYWORDS)
    foreach(store IN ITEMS co autotune diagnostic vf logs lookup)
        add_test(NAME historyio-${store} COMMAND centurion-historyio-test ${store})
        set_tests_properties(historyio-${store} PROPERTIES TIMEOUT 5)
    endforeach()
    add_executable(centurion-kernelparamsmodel-test tests/kernelparamsmodel_test.cpp)
    target_link_libraries(centurion-kernelparamsmodel-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-kernelparamsmodel-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME kernelparamsmodel COMMAND centurion-kernelparamsmodel-test)
    add_executable(centurion-sysctltips-test tests/sysctltips_test.cpp src/sysctltips.h)
    target_link_libraries(centurion-sysctltips-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-sysctltips-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME sysctltips COMMAND centurion-sysctltips-test)
    add_executable(centurion-tur29-ui-test tests/tur29_ui_test.cpp)
    target_link_libraries(centurion-tur29-ui-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-tur29-ui-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME tur29-ui COMMAND centurion-tur29-ui-test)
    find_package(Threads REQUIRED)
    add_executable(centurion-telemetrycache-test tests/telemetrycache_test.cpp src/telemetrycache.h)
    target_link_libraries(centurion-telemetrycache-test PRIVATE Threads::Threads)
    add_test(NAME telemetrycache COMMAND centurion-telemetrycache-test)
    add_executable(centurion-hometab-test tests/hometab_test.cpp tests/healthalert_test.cpp tests/healthnavigation_test.cpp tests/sceneengine_test.cpp tests/homeguard_test.cpp tests/fwattrtab_test.cpp ${CENTURION_GUI_SOURCES})
    target_link_libraries(centurion-hometab-test PRIVATE $<TARGET_PROPERTY:centurion,LINK_LIBRARIES>)
    # Its own helper directory: the installed helpers must not answer when Centurion is installed on this machine.
    target_compile_definitions(centurion-hometab-test PRIVATE
        $<FILTER:$<TARGET_PROPERTY:centurion,COMPILE_DEFINITIONS>,EXCLUDE,^CENTURION_HELPER_DIR=>
        CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_HOME_TEST CENTURION_PRIVILEGED_FIXTURE)
    set_source_files_properties(tests/sceneengine_test.cpp tests/homeguard_test.cpp PROPERTIES COMPILE_OPTIONS -fno-access-control)
    foreach(scenario lock coverify hooks game amd policy history rule fullrule inherit tab import regression rules ruleswindow log limits light ryzen curvemode curvedisable curvesave curverace pmversion options optionswindow translate values source tray grid approvals stress gputrial gpusleep)
        add_test(NAME scenes-${scenario} COMMAND centurion-hometab-test --scenes ${scenario})
        set_tests_properties(scenes-${scenario} PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()
    # Fan guard, Auto recovery and device state on Home, against a fake helper, sysfs and clock.
    foreach(scenario sensors recovery fans fullspeed mux profile toggles limiter streams window exit watch hiddenlimits draft chargelimit unknownturbo panel misc)
        add_test(NAME homeguard-${scenario} COMMAND centurion-hometab-test --guard ${scenario})
        set_tests_properties(homeguard-${scenario} PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;CENTURION_UI=experimental")
    endforeach()
    # The Firmware page in both looks, against a fake sysfs tree and a fake EC. The base folder is read at start-up.
    set_source_files_properties(tests/fwattrtab_test.cpp PROPERTIES COMPILE_OPTIONS -fno-access-control)
    foreach(ui experimental classic)
        foreach(scenario limits oc)
            add_test(NAME firmware-${scenario}-${ui} COMMAND centurion-hometab-test --firmware ${scenario})
            set_tests_properties(firmware-${scenario}-${ui} PROPERTIES TIMEOUT 60
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;CENTURION_UI=${ui};CENTURION_FWATTR_BASE=${CMAKE_CURRENT_BINARY_DIR}/firmware-${scenario}-${ui}")
        endforeach()
    endforeach()
    # Both looks of the scene windows, whatever the user's own setting.
    set_property(TEST scenes-rules APPEND PROPERTY ENVIRONMENT "CENTURION_UI=classic")
    set_property(TEST scenes-options APPEND PROPERTY ENVIRONMENT "CENTURION_UI=classic")
    foreach(window ruleswindow optionswindow)
        set_property(TEST scenes-${window} APPEND PROPERTY ENVIRONMENT "CENTURION_UI=experimental")
    endforeach()
    # Read once at start-up by fwattrtab.cpp, so the test cannot set it itself.
    set_property(TEST scenes-limits APPEND PROPERTY ENVIRONMENT "CENTURION_FWATTR_BASE=${CMAKE_CURRENT_BINARY_DIR}/scenes-fwattr")
    set_property(TEST scenes-approvals APPEND PROPERTY ENVIRONMENT "CENTURION_FWATTR_BASE=${CMAKE_CURRENT_BINARY_DIR}/approvals-fwattr")
    add_test(NAME hometab COMMAND centurion-hometab-test)
    add_test(NAME drivedialog COMMAND centurion-hometab-test --drive-dialog)
    add_test(NAME overviewrefresh COMMAND centurion-hometab-test --overview)
    add_test(NAME healthalert COMMAND centurion-hometab-test --health-alert)
    add_test(NAME healthnavigation COMMAND centurion-hometab-test --health-nav)
    add_test(NAME systeminfo COMMAND centurion-hometab-test --system-info)
    add_test(NAME optimizelazy COMMAND centurion-hometab-test --optimize-lazy)
    add_executable(centurion-healthrefresh-test tests/healthrefresh_test.cpp)
    set_target_properties(centurion-healthrefresh-test PROPERTIES AUTOMOC OFF)
    add_test(NAME healthrefresh COMMAND centurion-healthrefresh-test)
    add_executable(centurion-healthperf-test tests/healthperf_test.cpp src/perfprobe.h)
    target_link_libraries(centurion-healthperf-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-healthperf-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME healthperf-enabled COMMAND centurion-healthperf-test enabled)
    add_test(NAME healthperf-disabled COMMAND centurion-healthperf-test disabled)
    add_test(NAME healthperf-no-log COMMAND centurion-healthperf-test no-log)
    set_tests_properties(healthperf-enabled healthperf-disabled healthperf-no-log PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME sensorbatch COMMAND centurion-hometab-test --sensor-batch)
    add_test(NAME slowdisk COMMAND centurion-hometab-test --slow-disk)
    set_tests_properties(optimizelazy slowdisk PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME sensorlifetime COMMAND centurion-hometab-test --sensor-lifetime)
    add_test(NAME quickpanel COMMAND centurion-hometab-test --quick-panel)
    add_test(NAME setupwizard COMMAND centurion-hometab-test --setup-wizard)
    add_test(NAME homedashboard COMMAND centurion-hometab-test --dashboard)
    add_test(NAME homedashboard-tall COMMAND centurion-hometab-test --dashboard --tall)
    add_test(NAME livetiles COMMAND centurion-hometab-test --live-tiles)
    add_test(NAME studiowidgets COMMAND centurion-hometab-test --studio-widgets)
    set_tests_properties(studiowidgets PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;CENTURION_UI=experimental")
    foreach(graphics plain rich)
        add_test(NAME miscpage-${graphics} COMMAND centurion-hometab-test --misc-page)
        set_tests_properties(miscpage-${graphics} PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;CENTURION_GRAPHICS=${graphics}")
    endforeach()
    add_test(NAME batterylive COMMAND centurion-hometab-test --battery-live)
    add_test(NAME dgpulifetime COMMAND centurion-hometab-test --dgpu)
    add_test(NAME batteryminute COMMAND centurion-hometab-test --minute)
    add_test(NAME batteryhistory COMMAND centurion-hometab-test --history)
    add_test(NAME batteryretry COMMAND centurion-hometab-test --retry)
    add_test(NAME hwmonparallel COMMAND centurion-hometab-test --hwmon-parallel)
    add_test(NAME hwmonmetadata COMMAND centurion-hometab-test --hwmon-metadata)
    add_test(NAME hwmoncontended COMMAND centurion-hometab-test --hwmon-contended)
    add_test(NAME hwmonnames COMMAND centurion-hometab-test --hwmon-names)
    add_test(NAME hwmonlocks COMMAND centurion-hometab-test --hwmon-locks)
    add_test(NAME discoverylocks COMMAND centurion-hometab-test --locks)
    set_tests_properties(hometab drivedialog overviewrefresh healthalert healthnavigation systeminfo sensorbatch sensorlifetime quickpanel setupwizard homedashboard homedashboard-tall livetiles dgpulifetime batterylive batteryminute batteryhistory batteryretry hwmonparallel hwmonmetadata hwmoncontended hwmonnames hwmonlocks discoverylocks PROPERTIES TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-telemetryservice-test tests/telemetryservice_test.cpp src/telemetryservice.cpp src/telemetryservice.h)
    target_link_libraries(centurion-telemetryservice-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-telemetryservice-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME telemetryservice COMMAND centurion-telemetryservice-test)
    set_tests_properties(telemetryservice PROPERTIES TIMEOUT 20)
    add_executable(centurion-userhelper-test tests/userhelper_test.cpp src/userhelper.cpp src/userhelper.h src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-userhelper-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-userhelper-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="/nonexistent-centurion-test")
    add_test(NAME userhelper COMMAND centurion-userhelper-test)
    set_tests_properties(userhelper PROPERTIES TIMEOUT 45)
    add_executable(centurion-consolelog-test tests/consolelog_test.cpp src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-consolelog-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-consolelog-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME consolelog COMMAND centurion-consolelog-test)
    set_tests_properties(consolelog PROPERTIES TIMEOUT 60)
    add_executable(centurion-helperdrain-test tests/helperdrain_test.cpp src/helperdrain.h)
    target_link_libraries(centurion-helperdrain-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-helperdrain-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME helperdrain COMMAND centurion-helperdrain-test)
    set_tests_properties(helperdrain PROPERTIES TIMEOUT 60)
    add_executable(centurion-presetapprovals-test tests/presetapprovals_test.cpp src/presetapprovals.cpp src/presetapprovals.h
        src/privileged.cpp src/operationevents.h src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-presetapprovals-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-presetapprovals-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="${CMAKE_CURRENT_BINARY_DIR}/presetapprovals-fixture" CENTURION_VERSION="fixture" CENTURION_PRIVILEGED_FIXTURE)
    add_test(NAME presetapprovals COMMAND centurion-presetapprovals-test)
    set_tests_properties(presetapprovals PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-privileged-lifecycle-test tests/privileged_lifecycle_test.cpp src/privileged.cpp src/operationevents.h src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-privileged-lifecycle-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-privileged-lifecycle-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_VERSION="fixture" CENTURION_PRIVILEGED_FIXTURE)
    add_test(NAME privileged-lifecycle COMMAND centurion-privileged-lifecycle-test)
    set_tests_properties(privileged-lifecycle PROPERTIES TIMEOUT 80)

    add_executable(centurion-unlock-test tests/unlock_test.cpp src/unlock.cpp src/unlock.h
        src/kernelparamspage.cpp src/kernelparamspage.h)
    target_link_libraries(centurion-unlock-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-unlock-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="/nonexistent-centurion-test")
    add_test(NAME unlock COMMAND centurion-unlock-test)
    set_tests_properties(unlock PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 10)

    add_executable(centurion-simulation-visual-test tests/simulation_visual_test.cpp
        src/simulation.cpp src/simulation.h src/theme.cpp src/theme.h src/charts.cpp src/charts.h
        src/vfcurvewidget.cpp src/vfcurvewidget.h src/i18n.cpp src/i18n.h)
    target_link_libraries(centurion-simulation-visual-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-simulation-visual-test PRIVATE QT_NO_KEYWORDS)
    qt_add_resources(centurion-simulation-visual-test visualtheme PREFIX /theme BASE data/theme FILES
        data/theme/check.png data/theme/check@2x.png data/theme/check-light.png data/theme/check-light@2x.png data/theme/chev-down.png data/theme/chev-down@2x.png
        data/theme/chev-up.png data/theme/chev-up@2x.png data/theme/chev-down-off.png data/theme/chev-down-off@2x.png)
    if(Qt6LinguistTools_FOUND)
        add_dependencies(centurion-simulation-visual-test centurion)
        target_compile_definitions(centurion-simulation-visual-test PRIVATE CENTURION_TEST_QM="${CMAKE_CURRENT_BINARY_DIR}/centurion_tr.qm")
    endif()
    foreach(scale IN ITEMS 1 1.25 1.5 1.75 2)
        set(visual_languages en)
        if(Qt6LinguistTools_FOUND)
            list(APPEND visual_languages tr)
        endif()
        foreach(lang IN LISTS visual_languages)
            foreach(visual_mode IN ITEMS experimental classic)
                add_test(NAME simulation-visual-${visual_mode}-${lang}-${scale} COMMAND centurion-simulation-visual-test)
                set_tests_properties(simulation-visual-${visual_mode}-${lang}-${scale} PROPERTIES
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=${scale};QT_FONT_DPI=96;CENTURION_LANG=${lang};CENTURION_VISUAL_MODE=${visual_mode};LC_ALL=C.UTF-8")
            endforeach()
        endforeach()
    endforeach()

    # Without the sanitizers, whatever the build: they answer a crash themselves.
    add_executable(centurion-crashlog-test tests/crashlog_test.cpp src/crashlog.cpp src/crashlog.h)
    target_link_libraries(centurion-crashlog-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-crashlog-test PRIVATE CENTURION_VERSION="fixture")
    target_compile_options(centurion-crashlog-test PRIVATE -O0 -fno-sanitize=all)
    target_link_options(centurion-crashlog-test PRIVATE -fno-sanitize=all)
    add_test(NAME crashlog COMMAND centurion-crashlog-test)
    set_tests_properties(crashlog PROPERTIES TIMEOUT 30)

    add_executable(centurion-frametime-test tests/frametime_test.cpp src/frametime.h)
    add_test(NAME frametime COMMAND centurion-frametime-test)
    add_executable(centurion-appearance-layout-test tests/appearance_layout_test.cpp src/theme.cpp src/theme.h src/charts.cpp src/charts.h)
    target_link_libraries(centurion-appearance-layout-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-appearance-layout-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME appearance-layout COMMAND centurion-appearance-layout-test)
    set_tests_properties(appearance-layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-columnbox-test tests/columnbox_test.cpp src/experimentalui.h src/glyphs.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-columnbox-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-columnbox-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME columnbox COMMAND centurion-columnbox-test)
    set_tests_properties(columnbox PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-dialogsizes-test tests/dialogsizes_test.cpp src/dialogsizes.h src/tablefit.h src/glyphs.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-dialogsizes-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-dialogsizes-test PRIVATE QT_NO_KEYWORDS)
    foreach(ui experimental classic)
        add_test(NAME dialogsizes-${ui} COMMAND centurion-dialogsizes-test ${ui})
        set_tests_properties(dialogsizes-${ui} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    endforeach()
    add_executable(centurion-columnturn-test tests/columnturn_test.cpp src/experimentalui.h src/glyphs.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-columnturn-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-columnturn-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME columnturn COMMAND centurion-columnturn-test)
    set_tests_properties(columnturn PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-layoutrest-test tests/layoutrest_test.cpp src/sceneicons.cpp src/sceneicons.h src/wraprow.h src/healthboard.h src/homeparts.h src/experimentalui.h src/shell.cpp src/shell.h src/livetiles.cpp src/livetiles.h
        src/theme.cpp src/theme.h)
    target_link_libraries(centurion-layoutrest-test PRIVATE Qt6::Widgets Qt6::Svg)
    target_compile_definitions(centurion-layoutrest-test PRIVATE QT_NO_KEYWORDS CENTURION_VERSION="fixture")
    add_test(NAME layoutrest COMMAND centurion-layoutrest-test)
    set_tests_properties(layoutrest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-outputtables-test tests/outputtables_test.cpp src/outputtables.cpp src/outputtables.h src/theme.cpp src/theme.h src/charts.cpp src/charts.h)
    target_link_libraries(centurion-outputtables-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-outputtables-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME outputtables COMMAND centurion-outputtables-test)
    set_tests_properties(outputtables PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-calibrationdialog-test tests/calibrationdialog_test.cpp src/calibrationdialog.cpp src/calibrationdialog.h
        src/calibrationplan.h src/consolelog.cpp src/consolelog.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-calibrationdialog-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-calibrationdialog-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME calibration-dialog COMMAND centurion-calibrationdialog-test)
    set_tests_properties(calibration-dialog PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    add_executable(centurion-calibrationreportpage-test tests/calibrationreportpage_test.cpp
        src/calibrationreportpage.cpp src/calibrationreportpage.h src/calibrationcharts.h src/calibrationreportmodel.h src/consolelog.cpp src/consolelog.h
        src/charts.cpp src/charts.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-calibrationreportpage-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-calibrationreportpage-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME calibration-report-page COMMAND centurion-calibrationreportpage-test)
    set_tests_properties(calibration-report-page PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    add_executable(centurion-workspacestate-test tests/workspacestate_test.cpp)
    target_link_libraries(centurion-workspacestate-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-workspacestate-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME workspace-state COMMAND centurion-workspacestate-test)
    set_tests_properties(workspace-state PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-navigationtargets-test tests/navigationtargets_test.cpp src/navigationtargets.h)
    target_link_libraries(centurion-navigationtargets-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-navigationtargets-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME navigation-targets COMMAND centurion-navigationtargets-test)
    set_tests_properties(navigation-targets PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-smulayout-test tests/smulayout_test.cpp src/smulayout.cpp src/smulayout.h)
    target_link_libraries(centurion-smulayout-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-smulayout-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME smulayout COMMAND centurion-smulayout-test)
    add_executable(centurion-lazywidget-test tests/lazywidget_test.cpp src/lazywidget.h)
    target_link_libraries(centurion-lazywidget-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-lazywidget-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME lazywidget COMMAND centurion-lazywidget-test)
    set_tests_properties(lazywidget PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-blocklog-test tests/blocklog_test.cpp src/blocklog.cpp src/blocklog.h)
    target_link_libraries(centurion-blocklog-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-blocklog-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME blocklog COMMAND centurion-blocklog-test)
    add_executable(centurion-blacklistmodel-test tests/blacklistmodel_test.cpp src/blacklistmodel.h)
    target_link_libraries(centurion-blacklistmodel-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-blacklistmodel-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME blacklistmodel COMMAND centurion-blacklistmodel-test)
    set_tests_properties(blacklistmodel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-nvregdialog-test tests/nvregdialog_test.cpp src/nvregdialog.cpp src/nvregdialog.h
        src/theme.cpp src/theme.h src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-nvregdialog-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-nvregdialog-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test")
    add_test(NAME nvregdialog COMMAND centurion-nvregdialog-test)
    set_tests_properties(nvregdialog PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-memorydialog-test tests/memorydialog_test.cpp src/memorydialog.cpp src/memorydialog.h
        src/livetiles.cpp src/livetiles.h
        src/theme.cpp src/theme.h)
    target_link_libraries(centurion-memorydialog-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-memorydialog-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test")
    add_test(NAME memorydialog COMMAND centurion-memorydialog-test)
    set_tests_properties(memorydialog PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-combopopupdefer-test tests/combopopupdefer_test.cpp src/combopopupdefer.h)
    target_link_libraries(centurion-combopopupdefer-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-combopopupdefer-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME combopopupdefer COMMAND centurion-combopopupdefer-test)
    set_tests_properties(combopopupdefer PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-bootmodel-test tests/bootmodel_test.cpp src/bootmodel.h)
    target_link_libraries(centurion-bootmodel-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-bootmodel-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME bootmodel COMMAND centurion-bootmodel-test)
    add_executable(centurion-measurements-test tests/measurements_test.cpp src/measurements.cpp src/measurements.h)
    target_link_libraries(centurion-measurements-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-measurements-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME measurements COMMAND centurion-measurements-test)
    add_executable(centurion-curvefit-test tests/curvefit_test.cpp src/curvefit.h)
    add_test(NAME curvefit COMMAND centurion-curvefit-test)
    add_executable(centurion-scenerules-test tests/scenerules_test.cpp src/scenerules.h)
    target_link_libraries(centurion-scenerules-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-scenerules-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME scenerules COMMAND centurion-scenerules-test)
    add_executable(centurion-scenepolicy-test tests/scenepolicy_test.cpp src/scenepolicy.h)
    target_link_libraries(centurion-scenepolicy-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-scenepolicy-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME scenepolicy COMMAND centurion-scenepolicy-test)
    add_executable(centurion-tlpprofile-test tests/tlpprofile_test.cpp src/platformprofile.cpp src/platformprofile.h src/profileverify.h)
    target_link_libraries(centurion-tlpprofile-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-tlpprofile-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME tlpprofile COMMAND centurion-tlpprofile-test)
    add_executable(centurion-theme-runtime-test tests/theme_runtime_test.cpp src/theme.cpp src/theme.h)
    target_link_libraries(centurion-theme-runtime-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-theme-runtime-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME theme-runtime COMMAND centurion-theme-runtime-test)
    set_tests_properties(theme-runtime PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-tuningviewstate-test tests/tuningviewstate_test.cpp src/tuningviewstate.h)
    target_link_libraries(centurion-tuningviewstate-test PRIVATE Qt6::Core)
    add_test(NAME tuningviewstate COMMAND centurion-tuningviewstate-test)
    add_executable(centurion-tuneplan-test tests/tuneplan_test.cpp src/tuneplan.h src/effectwords.h src/knobcatalog.h src/tunehistory.h)
    target_link_libraries(centurion-tuneplan-test PRIVATE Qt6::Core)
    add_test(NAME tuneplan COMMAND centurion-tuneplan-test ${CMAKE_CURRENT_SOURCE_DIR}/../crates/centurion-helpers/src/tune.rs)
    add_executable(centurion-tunerefusal-test tests/tunerefusal_test.cpp src/tunerefusal.h src/knobcatalog.h)
    target_link_libraries(centurion-tunerefusal-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-tunerefusal-test PRIVATE TURKISH="${CMAKE_CURRENT_SOURCE_DIR}/i18n/centurion_tr.ts")
    add_test(NAME tunerefusal COMMAND centurion-tunerefusal-test)
    add_executable(centurion-workloadnote-test tests/workloadnote_test.cpp src/workloadnote.h)
    target_link_libraries(centurion-workloadnote-test PRIVATE Qt6::Core)
    add_test(NAME workloadnote COMMAND centurion-workloadnote-test ${CMAKE_CURRENT_SOURCE_DIR}/../crates/centurion-helpers/src/workload.rs ${CMAKE_CURRENT_SOURCE_DIR}/i18n/centurion_tr.ts)
    add_executable(centurion-weightgraph-test tests/weightgraph_test.cpp src/weightgraph.h src/effectwords.h)
    target_link_libraries(centurion-weightgraph-test PRIVATE Qt6::Core)
    add_test(NAME weightgraph COMMAND centurion-weightgraph-test)
    add_executable(centurion-tuneissues-test tests/tuneissues_test.cpp src/tuneissues.h)
    target_link_libraries(centurion-tuneissues-test PRIVATE Qt6::Widgets)
    add_test(NAME tuneissues COMMAND centurion-tuneissues-test)
    set_tests_properties(tuneissues PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-draftidentity-test tests/draftidentity_test.cpp)
    target_link_libraries(centurion-draftidentity-test PRIVATE Qt6::Core)
    add_test(NAME draftidentity COMMAND centurion-draftidentity-test)
    # Health diagnostics (Evidence Lab, Investigations, System tools): pure report functions over fixtures.
    set(DIAG_TEST_SOURCES src/diagreport.cpp src/diagsources.cpp src/advanceddiagnostics.cpp src/evidencereports.cpp src/componentreports.cpp
        src/systemdiagnostics.cpp src/diagnostictools.cpp src/eventinfo.cpp src/distroprofile.cpp src/sleepadvice.cpp
        src/coevidence.cpp src/costrategy.cpp src/cotestpreset.cpp src/cotestpreset.h src/consolelog.cpp)
    target_sources(centurion-simulation-visual-test PRIVATE ${DIAG_TEST_SOURCES})
    add_executable(centurion-advanceddiagnostics-test tests/advanceddiagnostics_test.cpp ${DIAG_TEST_SOURCES})
    target_link_libraries(centurion-advanceddiagnostics-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-advanceddiagnostics-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME advanceddiagnostics COMMAND centurion-advanceddiagnostics-test)
    add_executable(centurion-healthcenter-test tests/healthcenter_test.cpp src/healthcenter.cpp src/healthcenter_incidents.cpp
        src/healthcenter_power.cpp src/healthcenter_system.cpp src/flightrec.cpp ${DIAG_TEST_SOURCES})
    target_link_libraries(centurion-healthcenter-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-healthcenter-test PRIVATE QT_NO_KEYWORDS)
    if(CENTURION_SANITIZE)  # a missing reading (NaN) made an integer; "undefined" leaves this check out
        target_compile_options(centurion-healthcenter-test PRIVATE -fsanitize=float-cast-overflow)
    endif()
    add_test(NAME healthcenter COMMAND centurion-healthcenter-test)
    add_executable(centurion-healthevidence-test tests/healthevidence_test.cpp src/healthevidence.cpp src/healthevidence.h
        src/diagreportview.h src/theme.cpp src/theme.h ${DIAG_TEST_SOURCES})
    target_link_libraries(centurion-healthevidence-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-healthevidence-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="/nonexistent")
    add_test(NAME healthevidence COMMAND centurion-healthevidence-test)
    set_tests_properties(healthevidence PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-diagnostictools-test tests/diagnostictools_test.cpp ${DIAG_TEST_SOURCES})
    target_link_libraries(centurion-diagnostictools-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-diagnostictools-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME diagnostictools COMMAND centurion-diagnostictools-test)
    add_executable(centurion-testingmodel-test tests/testingmodel_test.cpp
        src/testingmodel.cpp src/pcihardware.cpp src/diagreport.cpp src/diagsources.cpp)
    target_link_libraries(centurion-testingmodel-test PRIVATE Qt6::Core Qt6::DBus)
    target_compile_definitions(centurion-testingmodel-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME health-testing-model COMMAND centurion-testingmodel-test)
    add_executable(centurion-testingknobdialog-test tests/testingknobdialog_test.cpp src/nvmeload.cpp src/nvmeload.h src/helperstream.cpp src/helperstream.h src/limitwatch.cpp src/limitwatch.h src/acpievents.cpp src/acpievents.h src/testingknobdialog.cpp src/testingknobdialog.h src/testingexperiment.cpp src/testingexperiment.h
        src/testingmodel.cpp src/pcihardware.cpp src/diagreport.cpp src/diagsources.cpp src/trialbar.cpp src/trialbar.h src/theme.cpp src/theme.h src/privileged.cpp src/operationevents.h src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-testingknobdialog-test PRIVATE Qt6::Widgets Qt6::DBus)
    target_compile_definitions(centurion-testingknobdialog-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_VERSION="fixture" CENTURION_PRIVILEGED_FIXTURE)
    add_test(NAME health-testing-dialog COMMAND centurion-testingknobdialog-test)
    set_tests_properties(health-testing-dialog PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
    add_executable(centurion-gui-tests tests/int64spinbox_test.cpp src/int64spinbox.cpp src/int64spinbox.h)
    target_link_libraries(centurion-gui-tests PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-gui-tests PRIVATE QT_NO_KEYWORDS)
    add_test(NAME int64spinbox COMMAND centurion-gui-tests)
    add_executable(centurion-sleepadvice-test tests/sleepadvice_test.cpp src/sleepadvice.cpp src/sleepadvice.h)
    target_link_libraries(centurion-sleepadvice-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-sleepadvice-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME sleepadvice COMMAND centurion-sleepadvice-test)
    add_executable(centurion-flightrec-test tests/flightrec_test.cpp src/flightrec.cpp src/flightrec.h)
    target_link_libraries(centurion-flightrec-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-flightrec-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME flightrec COMMAND centurion-flightrec-test)
    add_executable(centurion-insights-test tests/insights_test.cpp src/insights.cpp src/insights.h src/runtimedeps.cpp src/runtimedeps.h src/autotunereport.cpp src/autotunereport.h src/diagsources.cpp src/flightrec.cpp src/outputtables.cpp src/outputtables.h src/theme.cpp src/theme.h src/charts.cpp src/charts.h)
    target_link_libraries(centurion-insights-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-insights-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME insights COMMAND centurion-insights-test)
    set_tests_properties(insights PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-autotunereport-test tests/autotunereport_test.cpp src/autotunereport.cpp src/autotunereport.h)
    target_link_libraries(centurion-autotunereport-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-autotunereport-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME autotunereport COMMAND centurion-autotunereport-test)
    add_executable(centurion-report-features-test tests/report_features_test.cpp src/autotunereport.cpp src/autotunereport.h src/diagsources.cpp)
    target_link_libraries(centurion-report-features-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-report-features-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME report-features COMMAND centurion-report-features-test)
    add_executable(centurion-memtest-test tests/memtest_test.cpp src/memtest.cpp src/memtest.h)
    target_link_libraries(centurion-memtest-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-memtest-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME memtest COMMAND centurion-memtest-test)
    add_executable(centurion-gpustress-test tests/gpustress_test.cpp src/gpustress.cpp src/gpustress.h src/curvehistory.cpp src/curvehistory.h)
    target_link_libraries(centurion-gpustress-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-gpustress-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME gpustress COMMAND centurion-gpustress-test)
    add_executable(centurion-lightingframes-test tests/lightingframes_test.cpp src/lightingframes.cpp src/screeneffects.cpp src/screeneffects.h src/soundeffects.cpp)
    target_link_libraries(centurion-lightingframes-test PRIVATE Qt6::Gui)
    target_compile_definitions(centurion-lightingframes-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME lightingframes COMMAND centurion-lightingframes-test)
    add_executable(centurion-screeneffects-test tests/screeneffects_test.cpp src/lightingframes.cpp src/screeneffects.cpp src/screeneffects.h src/soundeffects.cpp)
    target_link_libraries(centurion-screeneffects-test PRIVATE Qt6::Gui)
    target_compile_definitions(centurion-screeneffects-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME screeneffects COMMAND centurion-screeneffects-test)
    add_executable(centurion-reactivelighting-test tests/reactivelighting_test.cpp
        src/reactivelighting.cpp src/reactivelighting.h src/soundoutput.cpp src/soundoutput.h src/syncdialog.cpp src/syncdialog.h src/lightingframes.cpp src/screeneffects.cpp src/screeneffects.h src/soundeffects.cpp src/screenportal.cpp src/screenportal.h
        src/soundsource.cpp src/soundsource.h src/soundring.h src/songwatch.cpp src/songwatch.h
        src/lightingsources.cpp src/lightingsources.h src/lampcanvas.cpp src/lampcanvas.h
        src/resourcereactive.cpp src/resourcereactive.h src/lightingpages.cpp src/lightingpages.h
        src/lighting.cpp src/lighting.h
        src/lightingaccess.cpp src/lightingaccess.h
        src/lightingtab.cpp src/lightingtab.h src/zone4tab.cpp src/zone4tab.h
        src/kblayout.cpp src/kblayout.h src/diagsources.cpp src/theme.cpp src/theme.h
        src/unlock.cpp src/unlock.h src/operationevents.h
        src/consolelog.cpp src/consolelog.h)
    target_link_libraries(centurion-reactivelighting-test PRIVATE Qt6::Widgets Qt6::DBus)
    set_source_files_properties(tests/reactivelighting_test.cpp PROPERTIES COMPILE_OPTIONS -fno-access-control)
    target_compile_definitions(centurion-reactivelighting-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="${CENTURION_HELPER_DIR}")
    if(TARGET Qt6::Multimedia)
        target_link_libraries(centurion-reactivelighting-test PRIVATE Qt6::Multimedia)
    endif()
    if(CENTURION_XKB AND XKBCOMMON_FOUND)
        target_link_libraries(centurion-reactivelighting-test PRIVATE PkgConfig::XKBCOMMON)
        target_compile_definitions(centurion-reactivelighting-test PRIVATE CENTURION_HAVE_XKB)
    endif()
    add_test(NAME reactivelighting COMMAND centurion-reactivelighting-test)
    if(CENTURION_XKB AND XKBCOMMON_FOUND)
        # Finding the keyboard layout: settings files, and a stand-in compositor where libwayland-server is there.
        add_executable(centurion-kblayout-test tests/kblayout_test.cpp src/kblayout.cpp src/kblayout.h
            src/lighting.cpp src/lighting.h src/lightingaccess.cpp src/lightingaccess.h src/consolelog.cpp src/consolelog.h
            src/theme.cpp src/theme.h)
        target_link_libraries(centurion-kblayout-test PRIVATE Qt6::Widgets PkgConfig::XKBCOMMON)
        target_compile_definitions(centurion-kblayout-test PRIVATE QT_NO_KEYWORDS CENTURION_HAVE_XKB CENTURION_HELPER_DIR="${CENTURION_HELPER_DIR}")
        pkg_check_modules(WAYLAND_SERVER QUIET IMPORTED_TARGET wayland-server)
        if(WAYLAND_CLIENT_FOUND AND WAYLAND_SERVER_FOUND)
            target_link_libraries(centurion-kblayout-test PRIVATE PkgConfig::WAYLAND_CLIENT PkgConfig::WAYLAND_SERVER)
            target_compile_definitions(centurion-kblayout-test PRIVATE CENTURION_HAVE_WAYLAND)
        endif()
        add_test(NAME kblayout COMMAND centurion-kblayout-test)
        set_tests_properties(kblayout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    endif()
    set_tests_properties(reactivelighting PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    # The X11 screen capture needs an X server; without xvfb-run it is not tested.
    find_program(XVFB_RUN xvfb-run)
    if(XVFB_RUN)
        add_test(NAME reactivelighting-x11 COMMAND ${XVFB_RUN} -a -s "-screen 0 1920x1080x24" $<TARGET_FILE:centurion-reactivelighting-test>)
        set_tests_properties(reactivelighting-x11 PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb" TIMEOUT 60)
    endif()
    add_executable(centurion-resourcereactive-test tests/resourcereactive_test.cpp
        src/resourcereactive.cpp src/resourcereactive.h src/lightingsources.cpp src/lightingsources.h
        src/lampcanvas.cpp src/lampcanvas.h src/lightingframes.cpp src/screeneffects.cpp src/screeneffects.h src/soundeffects.cpp src/lightingaccess.cpp src/lightingaccess.h
        src/kblayout.cpp src/kblayout.h src/lighting.cpp src/lighting.h src/consolelog.cpp src/consolelog.h
        src/theme.cpp src/theme.h)
    target_link_libraries(centurion-resourcereactive-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-resourcereactive-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="${CENTURION_HELPER_DIR}")
    # NVML stand-in, found as libnvidia-ml.so.1 through LD_LIBRARY_PATH.
    add_library(centurion-fake-nvml SHARED tests/fake_nvml.cpp)
    set_target_properties(centurion-fake-nvml PROPERTIES OUTPUT_NAME nvidia-ml SOVERSION 1
                          LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fake-nvml)
    add_dependencies(centurion-resourcereactive-test centurion-fake-nvml)
    if(Qt6LinguistTools_FOUND)
        # The Turkish percent spin boxes ("%50") are checked against the compiled translation.
        add_dependencies(centurion-resourcereactive-test centurion_lrelease)
        target_compile_definitions(centurion-resourcereactive-test PRIVATE CENTURION_TEST_QM="${CMAKE_CURRENT_BINARY_DIR}/centurion_tr.qm")
    endif()
    add_test(NAME resourcereactive COMMAND centurion-resourcereactive-test)
    set_tests_properties(resourcereactive PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/fake-nvml" TIMEOUT 30)
    # GPU Curve on the real NvidiaTab: fake NVML/CUDA/nvidia-smi, privileged:: stand-ins, no writes.
    add_library(centurion-fake-nvml-minimal SHARED tests/fake_nvml.cpp)
    target_compile_definitions(centurion-fake-nvml-minimal PRIVATE CENTURION_FAKE_NVML_MINIMAL)
    set_target_properties(centurion-fake-nvml-minimal PROPERTIES OUTPUT_NAME nvidia-ml SOVERSION 1
                          LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fake-nvml-minimal)
    add_library(centurion-fake-cuda SHARED tests/fake_cuda.cpp)
    set_target_properties(centurion-fake-cuda PROPERTIES OUTPUT_NAME cuda SOVERSION 1
                          LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fake-cuda)
    add_executable(centurion-gpucurve-test tests/gpucurve_test.cpp
        src/nvidiatab.cpp src/nvidiatab.h src/vfcurvewidget.cpp src/vfcurvewidget.h src/vfshape.h src/vflive.h
        src/platformprofile.cpp src/platformprofile.h
        src/vfclockprobe.h src/unlock.cpp src/unlock.h src/theme.cpp src/theme.h src/charts.cpp src/charts.h
        src/consolelog.cpp src/consolelog.h src/trialbar.cpp src/trialbar.h src/nvregdialog.cpp src/nvregdialog.h
        src/userhelper.cpp src/userhelper.h src/diagsources.cpp src/diagsources.h src/operationevents.h
        src/livetiles.cpp src/livetiles.h src/undervoltdialog.cpp src/undervoltdialog.h src/uvevidence.cpp src/uvevidence.h
        src/uvplan.h src/curvehistory.cpp src/curvehistory.h src/gpustress.cpp src/gpustress.h src/i18n.cpp src/i18n.h)
    target_link_libraries(centurion-gpucurve-test PRIVATE Qt6::Widgets ${CMAKE_DL_LIBS})
    target_compile_definitions(centurion-gpucurve-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_VERSION="fixture")
    add_dependencies(centurion-gpucurve-test centurion-fake-nvml centurion-fake-nvml-minimal centurion-fake-cuda)
    add_test(NAME gpucurve COMMAND centurion-gpucurve-test)
    set_tests_properties(gpucurve PROPERTIES TIMEOUT 120 ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/fake-nvml:${CMAKE_CURRENT_BINARY_DIR}/fake-cuda")
    add_test(NAME gpucurve-widget-150 COMMAND centurion-gpucurve-test --widget)
    set_tests_properties(gpucurve-widget-150 PROPERTIES TIMEOUT 60 ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1.5")
    # The live readout changes its length every second: at no width may that move the graph.
    set(_steady_env "QT_QPA_PLATFORM=offscreen;CENTURION_UI=experimental;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/fake-nvml:${CMAKE_CURRENT_BINARY_DIR}/fake-cuda")
    add_test(NAME gpucurve-steady COMMAND centurion-gpucurve-test --steady)
    set_tests_properties(gpucurve-steady PROPERTIES TIMEOUT 120 ENVIRONMENT "${_steady_env}")
    # A hand on the graph: dragging, undo, reset, unsaved edits.
    add_test(NAME gpucurve-edit COMMAND centurion-gpucurve-test --edit)
    set_tests_properties(gpucurve-edit PROPERTIES TIMEOUT 120 ENVIRONMENT "${_steady_env}")
    # The page made as small as it goes, over and over.
    add_test(NAME gpucurve-shrink COMMAND centurion-gpucurve-test --shrink)
    set_tests_properties(gpucurve-shrink PROPERTIES TIMEOUT 120 ENVIRONMENT "${_steady_env}")
    if(Qt6LinguistTools_FOUND)
        add_dependencies(centurion-gpucurve-test centurion_lrelease)
        add_test(NAME gpucurve-steady-tr COMMAND centurion-gpucurve-test --steady)
        set_tests_properties(gpucurve-steady-tr PROPERTIES TIMEOUT 120 ENVIRONMENT
            "${_steady_env};CENTURION_TEST_QM=${CMAKE_CURRENT_BINARY_DIR}/centurion_tr.qm")
    endif()
    add_test(NAME gpucurve-minimal-nvml COMMAND centurion-gpucurve-test --minimal)
    set_tests_properties(gpucurve-minimal-nvml PROPERTIES TIMEOUT 30 ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/fake-nvml-minimal")
    add_executable(centurion-smudrift-test tests/smudrift_test.cpp src/smudrift.h)
    target_link_libraries(centurion-smudrift-test PRIVATE Qt6::Core)
    add_test(NAME smudrift COMMAND centurion-smudrift-test)
    # Trial revert on the real IntelTab: privileged:: stand-ins, no writes.
    add_executable(centurion-inteltrial-test tests/inteltrial_test.cpp
        src/inteltab.cpp src/inteltab.h src/trialbar.cpp src/trialbar.h src/unlock.cpp src/unlock.h
        src/theme.cpp src/theme.h src/charts.cpp src/charts.h src/consolelog.cpp src/consolelog.h
        src/userhelper.cpp src/userhelper.h
        src/diagsources.cpp src/diagsources.h src/operationevents.h src/diagreportview.h)
    target_link_libraries(centurion-inteltrial-test PRIVATE Qt6::Widgets ${CMAKE_DL_LIBS})
    target_compile_definitions(centurion-inteltrial-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_VERSION="fixture")
    add_test(NAME inteltrial COMMAND centurion-inteltrial-test)
    set_tests_properties(inteltrial PROPERTIES TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The AMD GPU page on made-up sysfs trees: privileged:: stand-ins, no writes.
    add_executable(centurion-amdgputab-test tests/amdgputab_test.cpp
        src/amdgputab.cpp src/amdgputab.h src/amdgpu.cpp src/amdgpu.h src/foldgrid.h src/wraprow.h
        src/platformprofile.cpp src/platformprofile.h src/unlock.cpp src/unlock.h src/onscreen.h
        src/theme.cpp src/theme.h src/charts.cpp src/charts.h src/operationevents.h)
    target_link_libraries(centurion-amdgputab-test PRIVATE Qt6::Widgets Qt6::DBus)
    target_compile_definitions(centurion-amdgputab-test PRIVATE QT_NO_KEYWORDS
        CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_VERSION="fixture"
        AMDGPU_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/amdgpu/snapshots")
    set_source_files_properties(tests/amdgputab_test.cpp PROPERTIES COMPILE_OPTIONS -fno-access-control)
    foreach(ui experimental classic)
        add_test(NAME amdgputab-${ui} COMMAND centurion-amdgputab-test)
        set_tests_properties(amdgputab-${ui} PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;CENTURION_UI=${ui}")
    endforeach()
    add_executable(centurion-ryzenadvanced-test tests/ryzenadvanced_test.cpp src/ryzenadvanced.cpp src/ryzenadvanced.h)
    target_link_libraries(centurion-ryzenadvanced-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-ryzenadvanced-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME ryzenadvanced COMMAND centurion-ryzenadvanced-test)
    set_tests_properties(ryzenadvanced PROPERTIES TIMEOUT 15 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-cpuinventory-test tests/cpuinventory_test.cpp)
    target_link_libraries(centurion-cpuinventory-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-cpuinventory-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME cpuinventory COMMAND centurion-cpuinventory-test)
    set_tests_properties(cpuinventory PROPERTIES TIMEOUT 15 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-cpustress-test tests/cpustress_test.cpp src/cpustress.cpp src/cpustress.h)
    target_link_libraries(centurion-cpustress-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-cpustress-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME cpustress COMMAND centurion-cpustress-test)
    foreach(test IN ITEMS coarchive cohistory calibrationcoverage calibrationjobstatus curvereadback curvejournal structuredtools autotuneprogress tunejournal autotunehistory curvevalues vflive vfshape)
        add_executable(centurion-${test}-test tests/${test}_test.cpp)
        target_link_libraries(centurion-${test}-test PRIVATE Qt6::Core)
        target_compile_definitions(centurion-${test}-test PRIVATE QT_NO_KEYWORDS)
        add_test(NAME ${test} COMMAND centurion-${test}-test)
    endforeach()
    add_executable(centurion-uvplan-test tests/uvplan_test.cpp src/uvplan.h src/vfshape.h src/uvevidence.cpp src/uvevidence.h
        src/curvehistory.cpp src/curvehistory.h src/gpustress.cpp src/gpustress.h)
    target_link_libraries(centurion-uvplan-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-uvplan-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME uvplan COMMAND centurion-uvplan-test)
    foreach(test IN ITEMS coarchive tunejournal autotunehistory)
        target_sources(centurion-${test}-test PRIVATE src/diagsources.cpp)
    endforeach()
    add_executable(centurion-corecovery-test tests/corecovery_test.cpp src/corecovery.h src/diagsources.cpp)
    target_link_libraries(centurion-corecovery-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-corecovery-test PRIVATE QT_NO_KEYWORDS)
    foreach(record IN ITEMS boot lookup per all journal changes limits)
        add_test(NAME corecovery-${record} COMMAND centurion-corecovery-test ${record})
        set_tests_properties(corecovery-${record} PROPERTIES TIMEOUT 5)
    endforeach()
    add_executable(centurion-costrategy-test tests/costrategy_test.cpp src/costrategy.cpp src/costrategy.h src/cotestpreset.cpp src/cotestpreset.h)
    target_link_libraries(centurion-costrategy-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-costrategy-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME costrategy COMMAND centurion-costrategy-test)
    add_executable(centurion-coinsights-test tests/coinsights_test.cpp src/coinsights.cpp src/coinsights.h src/costrategy.h)
    target_link_libraries(centurion-coinsights-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-coinsights-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME coinsights COMMAND centurion-coinsights-test)
    add_executable(centurion-coevidence-test tests/coevidence_test.cpp src/coevidence.cpp src/coevidence.h src/costrategy.cpp src/costrategy.h src/cotestpreset.cpp src/cotestpreset.h)
    target_link_libraries(centurion-coevidence-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-coevidence-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME coevidence COMMAND centurion-coevidence-test)
    add_executable(centurion-slotmap-test tests/slotmap_test.cpp src/slotmap.h)
    target_compile_features(centurion-slotmap-test PRIVATE cxx_std_17)
    add_test(NAME slotmap COMMAND centurion-slotmap-test)
    add_executable(centurion-launcherwatch-test tests/launcherwatch_test.cpp src/launcherwatch.cpp src/launcherwatch.h src/consolelog.cpp)
    target_link_libraries(centurion-launcherwatch-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-launcherwatch-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME launcherwatch COMMAND centurion-launcherwatch-test)
    set_tests_properties(launcherwatch PROPERTIES TIMEOUT 90)
    add_executable(centurion-klogpage-test tests/klogpage_test.cpp src/klogpage.cpp src/klogpage.h src/monitorstatus.cpp src/klogview.cpp src/eventinfo.cpp
        src/privileged.cpp src/operationevents.h src/consolelog.cpp src/theme.cpp src/diagsources.cpp)
    target_link_libraries(centurion-klogpage-test PRIVATE Qt6::Widgets Qt6::DBus)
    target_compile_definitions(centurion-klogpage-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="/nonexistent-centurion-test" CENTURION_VERSION="fixture" CENTURION_PRIVILEGED_FIXTURE)
    add_test(NAME klogpage COMMAND centurion-klogpage-test)
    set_tests_properties(klogpage PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
    # NetPage against a fake netguard-helper the test writes into its helper directory.
    add_executable(centurion-netpage-test tests/netpage_test.cpp src/netpage.cpp src/netpage.h
        src/wifichannelview.cpp src/wifichannelview.h src/wifichannels.h src/livetiles.cpp src/livetiles.h
        src/blacklistmodel.h src/blocklog.cpp src/blocklog.h src/consolelog.cpp src/blocklistsubs.cpp src/blocklistsubs.h
        src/charts.cpp src/charts.h src/diagsources.cpp src/netfirewall.cpp src/netfirewall.h src/netrules.cpp
        src/netlookup.cpp src/netlookup.h src/outputtables.cpp src/outputtables.h src/theme.cpp src/theme.h src/unlock.h src/klogview.cpp src/eventinfo.cpp
        src/privileged.cpp src/operationevents.h src/traffic.cpp)
    target_link_libraries(centurion-netpage-test PRIVATE Qt6::Widgets Qt6::Network Qt6::DBus)
    target_compile_definitions(centurion-netpage-test PRIVATE QT_NO_KEYWORDS CENTURION_HELPER_DIR="${CMAKE_CURRENT_BINARY_DIR}/netpage-test-helpers"
        CENTURION_CONN_LOG="${CMAKE_CURRENT_BINARY_DIR}/netpage-test-connections.log" CENTURION_VERSION="fixture" CENTURION_PRIVILEGED_FIXTURE)
    add_test(NAME netpage COMMAND centurion-netpage-test)
    set_tests_properties(netpage PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
    add_executable(centurion-wifichannels-test tests/wifichannels_test.cpp src/wifichannelview.cpp src/wifichannelview.h
        src/wifichannels.h src/livetiles.cpp src/livetiles.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-wifichannels-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-wifichannels-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME wifichannels COMMAND centurion-wifichannels-test)
    set_tests_properties(wifichannels PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(centurion-klogview-test tests/klogview_test.cpp src/klogview.cpp src/klogview.h)
    target_link_libraries(centurion-klogview-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-klogview-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME klogview COMMAND centurion-klogview-test)
    add_executable(centurion-toolcatalog-test tests/toolcatalog_test.cpp src/toolcatalog.cpp src/toolcatalog.h ${DIAG_TEST_SOURCES})
    target_link_libraries(centurion-toolcatalog-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-toolcatalog-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME toolcatalog COMMAND centurion-toolcatalog-test)
    add_executable(centurion-notifyprefs-test tests/notifyprefs_test.cpp src/notifyprefs.cpp src/notifyprefs.h)
    target_link_libraries(centurion-notifyprefs-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-notifyprefs-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME notifyprefs COMMAND centurion-notifyprefs-test)
    add_executable(centurion-blocklistsubs-test tests/blocklistsubs_test.cpp src/blocklistsubs.cpp src/blocklistsubs.h)
    target_link_libraries(centurion-blocklistsubs-test PRIVATE Qt6::Core)
    add_test(NAME blocklistsubs COMMAND centurion-blocklistsubs-test)
    add_executable(centurion-traffic-test tests/traffic_test.cpp src/traffic.cpp src/traffic.h)
    target_link_libraries(centurion-traffic-test PRIVATE Qt6::Core)
    add_test(NAME traffic COMMAND centurion-traffic-test)
    add_executable(centurion-netrules-test tests/netrules_test.cpp src/netrules.cpp src/netrules.h)
    target_link_libraries(centurion-netrules-test PRIVATE Qt6::Network)
    add_test(NAME netrules COMMAND centurion-netrules-test)
    add_executable(centurion-batteryadvice-test tests/batteryadvice_test.cpp src/batteryadvice.cpp src/batteryadvice.h)
    target_link_libraries(centurion-batteryadvice-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-batteryadvice-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME batteryadvice COMMAND centurion-batteryadvice-test)
    add_executable(centurion-dgpuusage-test tests/dgpuusage_test.cpp src/dgpuusage.cpp src/dgpuusage.h)
    target_link_libraries(centurion-dgpuusage-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-dgpuusage-test PRIVATE QT_NO_KEYWORDS CENTURION_DGPU_TEST)
    add_test(NAME dgpuwriter COMMAND centurion-dgpuusage-test --writer)
    add_test(NAME batterywriter COMMAND centurion-hometab-test --writer)
    set_tests_properties(batterywriter PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME dgpuusage COMMAND centurion-dgpuusage-test)
    add_executable(centurion-cooling-test tests/coolingpage_test.cpp src/coolingpage.cpp src/coolingpage.h src/operationevents.h src/consolelog.cpp src/consolelog.h src/charts.cpp src/charts.h src/theme.cpp src/theme.h src/insights.cpp src/insights.h src/runtimedeps.cpp src/runtimedeps.h src/autotunereport.cpp src/autotunereport.h src/diagsources.cpp src/flightrec.cpp src/outputtables.cpp src/outputtables.h)
    target_link_libraries(centurion-cooling-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-cooling-test PRIVATE QT_NO_KEYWORDS CENTURION_COOLING_TEST CENTURION_HELPER_DIR="/nonexistent-centurion-test")
    add_test(NAME cooling COMMAND centurion-cooling-test)
    # The longest: with several jobs ctest starts them first, so none of them is left running alone at the end.
    set_tests_properties(cooling reactivelighting scenes-source lightingframes screeneffects PROPERTIES COST 60)
    add_executable(centurion-trialbar-test tests/trialbar_test.cpp src/trialbar.cpp src/trialbar.h src/operationevents.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-trialbar-test PRIVATE Qt6::Widgets)
    target_compile_definitions(centurion-trialbar-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME trialbar COMMAND centurion-trialbar-test)
    add_executable(centurion-i18n-test tests/i18n_test.cpp src/i18n.cpp src/i18n.h)
    target_link_libraries(centurion-i18n-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-i18n-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME i18n COMMAND centurion-i18n-test)
    add_executable(centurion-mangohud-test tests/mangohud_test.cpp src/mangohud.cpp src/mangohud.h)
    target_link_libraries(centurion-mangohud-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-mangohud-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME mangohud COMMAND centurion-mangohud-test)
    add_executable(centurion-eventinfo-test tests/eventinfo_test.cpp src/eventinfo.cpp src/eventinfo.h src/distroprofile.cpp src/distroprofile.h)
    target_link_libraries(centurion-eventinfo-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-eventinfo-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME eventinfo COMMAND centurion-eventinfo-test)
    add_executable(centurion-shortcuts-test tests/shortcuts_test.cpp)
    target_link_libraries(centurion-shortcuts-test PRIVATE Qt6::Gui Qt6::DBus)
    target_compile_definitions(centurion-shortcuts-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME shortcuts COMMAND centurion-shortcuts-test)
    add_executable(centurion-sceneicons-test tests/sceneicons_test.cpp src/sceneicons.cpp src/sceneicons.h src/theme.cpp src/theme.h)
    target_link_libraries(centurion-sceneicons-test PRIVATE Qt6::Widgets Qt6::Svg)
    target_compile_definitions(centurion-sceneicons-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME sceneicons COMMAND centurion-sceneicons-test)
    set_tests_properties(sceneicons PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(centurion-notifyorder-test tests/notifyorder_test.cpp src/notify.cpp src/notify.h)
    target_link_libraries(centurion-notifyorder-test PRIVATE Qt6::DBus Qt6::Gui)
    target_compile_definitions(centurion-notifyorder-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME notifyorder COMMAND centurion-notifyorder-test)
    add_executable(centurion-sceneexternal-test tests/sceneexternal_test.cpp src/sceneexternal.h)
    target_link_libraries(centurion-sceneexternal-test PRIVATE Qt6::Core)
    target_compile_definitions(centurion-sceneexternal-test PRIVATE QT_NO_KEYWORDS)
    add_test(NAME sceneexternal COMMAND centurion-sceneexternal-test)
    # Notifications against a fake service on a private session bus (skipped without dbus-run-session).
    find_program(DBUS_RUN_SESSION dbus-run-session)
    if(DBUS_RUN_SESSION)
        add_executable(centurion-notify-test tests/notify_test.cpp src/notify.cpp src/notify.h)
        target_link_libraries(centurion-notify-test PRIVATE Qt6::DBus Qt6::Gui)
        target_compile_definitions(centurion-notify-test PRIVATE QT_NO_KEYWORDS)
        add_test(NAME notify COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/dbus-session.conf
                 -- $<TARGET_FILE:centurion-notify-test>)
        add_executable(centurion-gamemodereply-test tests/gamemodereply_test.cpp src/gamemodereply.h)
        target_link_libraries(centurion-gamemodereply-test PRIVATE Qt6::DBus)
        target_compile_definitions(centurion-gamemodereply-test PRIVATE QT_NO_KEYWORDS)
        add_test(NAME gamemodereply COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/dbus-session.conf
                 -- $<TARGET_FILE:centurion-gamemodereply-test>)
        add_executable(centurion-songwatch-test tests/songwatch_test.cpp src/songwatch.cpp src/songwatch.h)
        target_link_libraries(centurion-songwatch-test PRIVATE Qt6::DBus)
        target_compile_definitions(centurion-songwatch-test PRIVATE QT_NO_KEYWORDS)
        add_test(NAME songwatch COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/dbus-session.conf
                 -- $<TARGET_FILE:centurion-songwatch-test>)
        set_tests_properties(songwatch PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
        # Audit additions: real-bus ownership changes, first activation and sensor clients.
        add_executable(centurion-notifyowner-test tests/notifyowner_test.cpp src/notify.cpp src/notify.h)
        target_link_libraries(centurion-notifyowner-test PRIVATE Qt6::DBus Qt6::Gui)
        target_compile_definitions(centurion-notifyowner-test PRIVATE QT_NO_KEYWORDS)
        add_test(NAME notifyowner COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/dbus-session.conf
                 -- $<TARGET_FILE:centurion-notifyowner-test>)
        set(_act ${CMAKE_CURRENT_BINARY_DIR}/notify-activation)
        file(GENERATE OUTPUT ${_act}/services/org.freedesktop.Notifications.service CONTENT
             "[D-BUS Service]\nName=org.freedesktop.Notifications\nExec=$<TARGET_FILE:centurion-notifyowner-test> --server\n")
        file(GENERATE OUTPUT ${_act}/bus.conf CONTENT
             "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth><servicedir>${_act}/services</servicedir><policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n")
        add_test(NAME notifyactivation COMMAND ${DBUS_RUN_SESSION} --config-file=${_act}/bus.conf
                 -- $<TARGET_FILE:centurion-notifyowner-test> --activation)
        add_test(NAME sensorclients COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/dbus-session.conf
                 -- $<TARGET_FILE:centurion-hometab-test> --sensor-clients)
        set_tests_properties(notifyowner notifyactivation sensorclients PROPERTIES TIMEOUT 60)
        set_tests_properties(sensorclients PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        # Screen capture portal client against a fake ScreenCast portal and fake gst-launch-1.0 / gst-inspect-1.0.
        add_executable(centurion-screenportal-test tests/screenportal_test.cpp src/screenportal.cpp src/screenportal.h src/consolelog.cpp src/consolelog.h)
        target_link_libraries(centurion-screenportal-test PRIVATE Qt6::Gui Qt6::DBus)
        target_compile_definitions(centurion-screenportal-test PRIVATE QT_NO_KEYWORDS)
        add_test(NAME screenportal COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/dbus-session.conf
                 -- $<TARGET_FILE:centurion-screenportal-test>)
        set_tests_properties(screenportal PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    endif()
    # The pages are measured in the bundled face: with the machine's own default font its width decided what fits in a row.
    file(CONFIGURE OUTPUT test-fonts.conf CONTENT [[<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig>
  <dir>@CMAKE_CURRENT_SOURCE_DIR@/data/fonts</dir>
  <cachedir>@CMAKE_CURRENT_BINARY_DIR@/test-fonts-cache</cachedir>
  <match target="pattern"><edit name="family" mode="append"><string>Centurion Display</string></edit></match>
</fontconfig>
]] @ONLY)
    get_property(tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${tests} APPEND PROPERTY ENVIRONMENT "FONTCONFIG_FILE=${CMAKE_CURRENT_BINARY_DIR}/test-fonts.conf")
endif()
