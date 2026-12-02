cmake_minimum_required(VERSION 3.22)
project(Duduck VERSION 0.11.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(TRIDUCK_BUILD_PLUGIN "Compiler le plugin JUCE (VST3, AU, Standalone)" ON)
option(TRIDUCK_BUILD_TESTS  "Compiler les tests du cœur DSP" ON)
option(TRIDUCK_BUILD_HOST_TEST "Compiler le test d'hôte qui charge le VST3 compilé" OFF)
option(TRIDUCK_BUILD_UI_SNAPSHOT "Compiler l'outil qui rend l'interface réelle en PNG" OFF)

# -----------------------------------------------------------------------------
# Tests du cœur DSP (aucune dépendance à JUCE)
# -----------------------------------------------------------------------------
if(TRIDUCK_BUILD_TESTS)
    add_executable(triduck_tests tests/main.cpp)
    target_include_directories(triduck_tests PRIVATE dsp)
    if(NOT MSVC)
        target_compile_options(triduck_tests PRIVATE -O2 -Wall -Wextra)
    else()
        target_compile_options(triduck_tests PRIVATE /utf-8)
    endif()
endif()

# -----------------------------------------------------------------------------
# Plugin JUCE
# -----------------------------------------------------------------------------
if(TRIDUCK_BUILD_PLUGIN)
    include(FetchContent)
    # Pour compiler sans réseau : -DFETCHCONTENT_SOURCE_DIR_JUCE=/chemin/vers/JUCE
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        9.0.6
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(JUCE)

    set(TRIDUCK_FORMATS VST3 Standalone)
    if(APPLE)
        list(APPEND TRIDUCK_FORMATS AU)
    endif()

    juce_add_plugin(Duduck
        COMPANY_NAME               "Duduck"
        BUNDLE_ID                  "com.duduck.plugin"
        PLUGIN_MANUFACTURER_CODE   Dudk
        PLUGIN_CODE                Dduk
        FORMATS                    ${TRIDUCK_FORMATS}
        PLUGIN_NAME                "Duduck"
        PRODUCT_NAME               "Duduck"
        IS_SYNTH                   FALSE
        NEEDS_MIDI_INPUT           FALSE
        NEEDS_MIDI_OUTPUT          FALSE
        IS_MIDI_EFFECT             FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        COPY_PLUGIN_AFTER_BUILD    FALSE
        AU_MAIN_TYPE               kAudioUnitType_Effect
        VST3_CATEGORIES            Fx Dynamics)

    # Polices embarquées (tirées d'Archivo et d'IBM Plex Mono, renommées) : même rendu sur Mac et Windows
    juce_add_binary_data(TriDuckFonts
        HEADER_NAME TriDuckFonts.h
        NAMESPACE   TriDuckFonts
        SOURCES     fonts/DuduckSans-Regular.ttf fonts/DuduckSans-Bold.ttf fonts/DuduckSans-ExtraBold.ttf fonts/DuduckSans-Title.ttf
                fonts/DuduckSans-Hero.ttf fonts/DuduckSans-Mark.ttf fonts/DuduckMono-Regular.ttf fonts/DuduckMono-SemiBold.ttf)
    set_target_properties(TriDuckFonts PROPERTIES POSITION_INDEPENDENT_CODE ON)

    target_sources(Duduck PRIVATE plugin/PluginProcessor.cpp plugin/PluginEditor.cpp)
    target_include_directories(Duduck PRIVATE dsp plugin)

    target_compile_definitions(Duduck PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

    # Sources en UTF-8 (accents, −, ∞) : MSVC doit le savoir
    if(MSVC)
        target_compile_options(Duduck PRIVATE /utf-8)
    endif()

    target_link_libraries(Duduck
        PRIVATE
            TriDuckFonts
            juce::juce_audio_utils
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_lto_flags
            juce::juce_recommended_warning_flags)
endif()

# -----------------------------------------------------------------------------
# Test d'hôte : charge le VST3 compilé comme une DAW (bus, latence, traitement, état)
# -----------------------------------------------------------------------------
if(TRIDUCK_BUILD_PLUGIN AND TRIDUCK_BUILD_HOST_TEST)
    juce_add_console_app(triduck_host_test PRODUCT_NAME "triduck_host_test")
    target_sources(triduck_host_test PRIVATE tests/host_test.cpp)
    target_compile_definitions(triduck_host_test PRIVATE
        JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(triduck_host_test
        PRIVATE juce::juce_audio_processors
        PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
    add_dependencies(triduck_host_test Duduck_VST3)
endif()

# -----------------------------------------------------------------------------
# Rendu de l'interface réelle en PNG après passage d'un kick + basse
# -----------------------------------------------------------------------------
if(TRIDUCK_BUILD_PLUGIN AND TRIDUCK_BUILD_UI_SNAPSHOT)
    juce_add_console_app(triduck_ui_snapshot PRODUCT_NAME "triduck_ui_snapshot")
    target_sources(triduck_ui_snapshot PRIVATE tests/ui_snapshot.cpp plugin/PluginProcessor.cpp plugin/PluginEditor.cpp)
    target_include_directories(triduck_ui_snapshot PRIVATE dsp plugin)
    target_compile_definitions(triduck_ui_snapshot PRIVATE
        JucePlugin_Name="Duduck" JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(triduck_ui_snapshot
        PRIVATE TriDuckFonts juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
endif()
