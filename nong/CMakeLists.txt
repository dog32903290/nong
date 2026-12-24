cmake_minimum_required(VERSION 3.22)

set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
project(Nong VERSION 0.17.2 LANGUAGES C CXX)

# 編好之後要不要裝到 ~/Library/Audio/Plug-Ins。Live 開著時要關掉（蓋掉 Live 正在用的插件會讓它當掉）。
option(NONG_INSTALL "Install the built plugins" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# JUCE：先用這台電腦上已經有的那份（柏為其他插件專案裡的 8.0.12），沒有才去下載同一版。
set(LOCAL_JUCE "$ENV{HOME}/Documents/GitHub/breath-residue-plugin/JUCE")
if(EXISTS "${LOCAL_JUCE}/CMakeLists.txt")
    add_subdirectory("${LOCAL_JUCE}" "${CMAKE_BINARY_DIR}/JUCE" EXCLUDE_FROM_ALL)
else()
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.12
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

# ---- 插件本體 ----
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/source/PluginProcessor.cpp")
    juce_add_plugin(Nong
        COMPANY_NAME "Chen Po-Wei"
        BUNDLE_ID "com.chenpowei.nong"
        IS_SYNTH TRUE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        MICROPHONE_PERMISSION_ENABLED TRUE
        MICROPHONE_PERMISSION_TEXT "Nong uses audio input when a track is set to Audio In." 
        COPY_PLUGIN_AFTER_BUILD ${NONG_INSTALL}
        PLUGIN_MANUFACTURER_CODE CPow
        PLUGIN_CODE Nng1
        FORMATS VST3 AU Standalone
        PRODUCT_NAME "Nong")

    target_sources(Nong PRIVATE
        source/Engine.cpp
        source/PluginProcessor.cpp
        source/FindFile.cpp
        source/PluginEditor.cpp)

    target_compile_definitions(Nong PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

    target_link_libraries(Nong
        PRIVATE
            juce::juce_audio_utils
            "-framework CoreServices"
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_lto_flags)
endif()

# ---- Nong Send：放在 Live 音軌上，把聲音送進 Nong 的某一軌 ----
juce_add_plugin(NongSend
    COMPANY_NAME "Chen Po-Wei"
    BUNDLE_ID "com.chenpowei.nongsend"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    PLUGIN_MANUFACTURER_CODE CPow
    PLUGIN_CODE Nng2
    FORMATS VST3 AU
    VST3_CATEGORIES Fx Tools
    PRODUCT_NAME "Nong Send")
target_sources(NongSend PRIVATE source/SendPlugin.cpp)
target_compile_definitions(NongSend PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(NongSend
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)

# ---- 離線測試工具 ----
juce_add_console_app(nong_render PRODUCT_NAME "nong_render")
target_sources(nong_render PRIVATE tools/render.cpp source/Engine.cpp)
target_compile_definitions(nong_render PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(nong_render PRIVATE
    juce::juce_audio_formats
    juce::juce_recommended_config_flags)

# ---- 看通道裡面（診斷用）：nong_bus <Live 的行程編號> ----
add_executable(nong_bus tools/bus.cpp)

# ---- 外殼的測試（帶子存檔、讀回）----
juce_add_console_app(nong_statetest PRODUCT_NAME "nong_statetest")
target_sources(nong_statetest PRIVATE tools/statetest.cpp source/Engine.cpp source/PluginProcessor.cpp source/FindFile.cpp source/PluginEditor.cpp)
target_compile_definitions(nong_statetest PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(nong_statetest PRIVATE
    juce::juce_audio_utils
    "-framework CoreServices"
    juce::juce_recommended_config_flags)
