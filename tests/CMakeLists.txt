add_test(NAME download_asset
    COMMAND ${CMAKE_COMMAND} "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/download_asset"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_download_asset.cmake)

function(swift_test name)
    qt_add_executable(${name} ${name}.cpp ${ARGN})
    target_link_libraries(${name} PRIVATE swift_app Qt6::Test)
    add_test(NAME ${name} COMMAND ${name})
    # on linux, offscreen lacks hardware opengl/vulkan, breaking qrhi in tst_views
    if(NOT SWIFT_IS_LINUX OR NOT name MATCHES "^tst_(views|mobile)$")
        set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
endfunction()

swift_test(tst_settings)
swift_test(tst_discord FakeCore.h)
swift_test(tst_translations)
swift_test(tst_theme)
swift_test(tst_playback FakeCore.h)
swift_test(tst_palette)
swift_test(tst_spectrum FakeCore.h)
swift_test(tst_covers)
swift_test(tst_views FakeCore.h)
swift_test(tst_local FakeCore.h)
swift_test(tst_session FakeCore.h)
swift_test(tst_jellyfin FakeCore.h FakeJellyfin.h)
swift_test(tst_updater)
swift_test(tst_tvcast)
swift_test(tst_wifijam FakeCore.h FakeJellyfin.h)
swift_test(tst_logrecorder)
swift_test(tst_spotifyapp FakeCore.h)
target_link_libraries(tst_tvcast PRIVATE swift_appplugin)
if(SWIFT_SOLOIST)
    swift_test(tst_soloist FakeCore.h)
endif()
# frames are read back through qrhi, which is only offered as a private api
# only this test binary, which is rebuilt with qt anyway
set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
target_link_libraries(tst_views PRIVATE swift_appplugin Qt6::GuiPrivate)
if(WIN32)
    find_program(SWIFT_POWERSHELL NAMES powershell pwsh)
    if(SWIFT_POWERSHELL)
        add_test(NAME windows_build_script
            COMMAND ${SWIFT_POWERSHELL} -NoProfile -ExecutionPolicy Bypass
                -File ${CMAKE_CURRENT_SOURCE_DIR}/check_windows_build.ps1)
    endif()
    swift_test(tst_windows FakeCore.h)
    target_link_libraries(tst_windows PRIVATE swift_appplugin Qt6::GuiPrivate)
endif()

# what a frame of the main window costs: run by hand, not by ctest
find_package(Qt6 REQUIRED COMPONENTS QuickPrivate)
qt_add_executable(bench_frames bench_frames.cpp FakeCore.h ViewRig.h)
target_link_libraries(bench_frames PRIVATE swift_app swift_appplugin Qt6::Test Qt6::GuiPrivate Qt6::QuickPrivate)

# every material symbol the qml names exists in the pinned font
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND AND SWIFT_ICON_CODEPOINTS)
    add_test(NAME icon_names
        COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/check_icon_names.py
            ${SWIFT_ICON_CODEPOINTS} ${PROJECT_SOURCE_DIR}/qml)
endif()
# a script line opening with a bracket runs on from the one before
if(Python3_FOUND)
    add_test(NAME translations_catalog
        COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/check_translations.py ${PROJECT_SOURCE_DIR})
    add_test(NAME qml_statements
        COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/check_qml_statements.py ${PROJECT_SOURCE_DIR}/qml)
endif()


swift_test(tst_menus FakeCore.h ViewRig.h)
target_link_libraries(tst_menus PRIVATE swift_appplugin Qt6::GuiPrivate)

swift_test(tst_segmented FakeCore.h ViewRig.h)
target_link_libraries(tst_segmented PRIVATE swift_appplugin Qt6::GuiPrivate)

swift_test(tst_mobile FakeCore.h ViewRig.h)
target_link_libraries(tst_mobile PRIVATE swift_appplugin Qt6::GuiPrivate)
