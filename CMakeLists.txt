cmake_minimum_required(VERSION 3.24)
project(LiteText VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Default to bundled Qt 6.8.3 if CMAKE_PREFIX_PATH not explicitly passed
if(MSVC AND NOT CMAKE_PREFIX_PATH AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/qt/6.8.3/msvc2022_64")
    list(APPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/third_party/qt/6.8.3/msvc2022_64")
endif()

option(BUILD_TESTING "构建自动化测试" ON)
option(LITETEXT_BUILD_BENCHMARKS "构建性能基准" ON)
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Core5Compat)
if(BUILD_TESTING OR LITETEXT_BUILD_BENCHMARKS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
endif()

if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/permissive-;/EHsc;/guard:cf>")
    add_link_options(/GUARD:CF /DYNAMICBASE /NXCOMPAT /CETCOMPAT)
elseif(MINGW)
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fstack-protector-strong")
    check_cxx_source_compiles("void f(char* p) { p[0] = 1; } int main() { char buf[32]; f(buf); return buf[0]; }" LITETEXT_MINGW_HAS_SSP)
    unset(CMAKE_REQUIRED_FLAGS)
    if(LITETEXT_MINGW_HAS_SSP)
        add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-fstack-protector-strong>")
        add_link_options(-fstack-protector-strong)
    endif()
    set(CMAKE_REQUIRED_FLAGS "-O2 -D_FORTIFY_SOURCE=2")
    check_cxx_source_compiles("#include <cstdio>\nint main(int c, char** v) { char buf[16]; std::snprintf(buf, sizeof(buf), \"%s\", c > 1 ? v[1] : \"ok\"); return buf[0] == 0; }" LITETEXT_MINGW_HAS_FORTIFY)
    unset(CMAKE_REQUIRED_FLAGS)
    if(LITETEXT_MINGW_HAS_FORTIFY)
        add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<NOT:$<CONFIG:Debug>>>:-D_FORTIFY_SOURCE=2>")
    endif()
    add_link_options(-Wl,--dynamicbase,--nxcompat,--high-entropy-va)
endif()
if(WIN32)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

option(LITETEXT_SANITIZERS "启用地址检测和编译器支持的未定义行为检测" OFF)
if(LITETEXT_SANITIZERS)
    if(MSVC)
        add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/fsanitize=address>")
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=address,undefined;-fno-omit-frame-pointer>")
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

include(cmake/scintilla.cmake)
include(cmake/lexilla.cmake)

if(MSVC)
    # /sdl 会把 strncpy 等 CRT 弃用警告升级为错误；第三方 Scintilla/Lexilla 源码仍在使用，故仅对本项目目标启用。
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/sdl>")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>")
endif()

# ============================================================================
# Layer 1: litetext_core (Pure core: Qt6::Core + Win32 only — ZERO Gui/Network)
# ============================================================================
add_library(litetext_unicode STATIC
    src/core/text/UnicodeFold.h
    src/adapters/ScintillaCaseFold.cpp
)
target_include_directories(litetext_unicode PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(litetext_unicode PRIVATE Qt6::Core scintilla_unicode)

add_library(litetext_core STATIC
    src/core/data/Table.h
    src/core/data/Table.cpp
    src/core/data/TableExport.cpp
    src/core/data/Query.h
    src/core/data/Query.cpp
    src/core/data/Structured.cpp
    src/core/async/SerialTaskQueue.h
    src/core/async/SerialTaskQueue.cpp
    include/litetext/PluginApi.h
    src/core/document/EolStyle.h
    src/core/document/EolStyle.cpp
    src/core/document/FileMetadata.h
    src/core/document/IDocument.h
    src/core/document/ISearchableDocument.h
    src/core/document/IPagedDocument.h
    src/core/document/IDraftTrackable.h
    src/core/document/IFileEditor.h
    src/core/document/IInlineCompletionView.h
    src/core/document/IEditorView.h
    src/core/io/AtomicFileWriter.h
    src/core/io/AtomicFileWriter.cpp
    src/core/io/Utf8Validator.h
    src/core/io/Utf8Validator.cpp
    src/core/io/PagedFile.cpp
    src/core/io/PagedFileIndex.cpp
    src/core/io/PagedFileSearch.cpp
    src/core/io/LargeFileOps.h
    src/core/io/LargeFileOps.cpp
    src/core/io/LargeFileStream.h
    src/core/io/LargeFileSplitMerge.cpp
    src/core/io/LargeFileReplace.cpp
    src/core/io/LargeFileDedupe.cpp
    src/core/io/LargeFileSort.cpp
    src/core/io/TextCodec.cpp
    src/core/text/TextActions.cpp
    src/core/io/FileIO.h
    src/core/io/FileIO.cpp
    src/core/storage/AppPaths.h
    src/core/storage/AppPaths.cpp
    src/core/storage/TextMarks.h
    src/core/storage/TextMarks.cpp
    src/core/storage/JsonConfigStore.h
    src/core/storage/JsonConfigStore.cpp
    src/core/storage/AppSettings.h
    src/core/storage/AppSettings.cpp
    src/core/storage/DraftStore.h
    src/core/storage/DraftStore.cpp
    src/core/storage/DraftFileLock.h
    src/core/storage/DraftSession.cpp
    src/core/storage/WorkspaceStore.h
    src/core/storage/WorkspaceStore.cpp
    src/core/text/GraphemeUtils.h
    src/core/text/GraphemeUtils.cpp
    src/core/text/TextLanguage.h
    src/core/text/TextLanguage.cpp
    src/core/text/DecimalKey.h
    src/core/text/LanguageDetector.h
    src/core/text/LanguageDetector.cpp
    src/core/text/DiffEngine.h
    src/core/text/DiffEngine.cpp
    src/core/text/AsyncMatchCounter.h
    src/core/text/AsyncMatchCounter.cpp
    src/core/text/LiteralMatcher.h
    src/core/text/LiteralMatcher.cpp
    src/core/text/ReplaceOrchestrator.h
    src/core/text/ReplaceOrchestrator.cpp
    src/core/platform/ProcessMetrics.h
    src/core/platform/ProcessMetrics.cpp
    src/core/platform/CredentialProtector.h
    src/core/platform/CredentialProtector.cpp
)

target_include_directories(litetext_core PUBLIC
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src"
)

target_link_libraries(litetext_core PUBLIC Qt6::Core PRIVATE litetext_unicode Qt6::Core5Compat)

if(WIN32)
    target_link_libraries(litetext_core PRIVATE psapi crypt32 iphlpapi ws2_32)
endif()

if(MSVC)
    target_compile_options(litetext_core PRIVATE /W4)
endif()

# ============================================================================
# Layer 2: litetext_ai (AI domain, providers, concurrent session service)
# ============================================================================
add_library(litetext_ai STATIC
    src/ai/AiTypes.h
    src/ai/AiSettings.h
    src/ai/AiSettings.cpp
    src/ai/AiTemplates.h
    src/ai/AiTemplates.cpp
    src/ai/AiRequestBuilder.h
    src/ai/AiRequestBuilder.cpp
    src/ai/provider/IAiProvider.h
    src/ai/provider/OpenAiCompatibleProvider.h
    src/ai/provider/OpenAiCompatibleProvider.cpp
    src/ai/client/AiRequestSession.h
    src/ai/client/AiRequestSession.cpp
    src/ai/client/AiService.h
    src/ai/client/AiService.cpp
)

target_link_libraries(litetext_ai PUBLIC
    litetext_core
    Qt6::Network
)

if(MSVC)
    target_compile_options(litetext_ai PRIVATE /W4)
endif()

# ============================================================================
# Layer 3: litetext_app (Headless controllers — ZERO Qt6::Widgets / Scintilla)
# ============================================================================
add_library(litetext_app STATIC
    src/app/IUserInteraction.h
    src/app/IAiUserInteraction.h
    src/app/IEditorHost.h
    src/app/DocumentManager.h
    src/app/DocumentManager.cpp
    src/app/DocumentClose.cpp
    src/app/SaveController.h
    src/app/SaveController.cpp
    src/app/DraftSessionController.h
    src/app/DraftSessionController.cpp
    src/app/AiController.h
    src/app/AiController.cpp
)

target_link_libraries(litetext_app PUBLIC
    litetext_core
    litetext_ai
)

if(MSVC)
    target_compile_options(litetext_app PRIVATE /W4)
endif()

# ============================================================================
# Layer 4: litetext_ui (Theme, Icons, Scintilla View/Doc, Modular Widgets & Dialogs)
# ============================================================================
add_library(litetext_ui STATIC
    src/ui/data/DataTools.h
    src/ui/data/TableGrid.h
    src/ui/data/TableWindow.cpp
    src/ui/data/DataTools.cpp
    src/ui/data/LargeFileTools.cpp
    src/ui/data/TaskProgress.h
    src/ui/data/LargeFileDialogs.h
    src/ui/data/LargeFileProgress.cpp
    src/ui/data/LargeFileDialogs.cpp
    src/ui/data/SearchPanel.cpp
    src/ui/data/SearchPanel.h
    src/ui/data/SearchPreview.cpp
    src/ui/data/SearchApply.cpp
    src/ui/data/SearchExtract.cpp
    src/ui/data/Assistant.cpp
    src/ui/theme/ThemePalette.h
    src/ui/theme/ThemeManager.h
    src/ui/theme/ThemeManager.cpp
    src/ui/theme/DiffHtmlRenderer.h
    src/ui/theme/DiffHtmlRenderer.cpp
    src/ui/icons/IconId.h
    src/ui/icons/AppIcons.h
    src/ui/icons/AppIcons.cpp
    src/ui/icons/IconPainters.h
    src/ui/icons/EditorIcons.cpp
    src/ui/icons/AiActionIcons.cpp
    src/ui/editor/GhostOverlayRenderer.h
    src/ui/editor/GhostOverlayRenderer.cpp
    src/ui/editor/PagedEditing.cpp
    src/ui/editor/LongLineScroll.cpp
    src/ui/editor/EditorTools.cpp
    src/ui/editor/EditorPanels.cpp
    src/ui/editor/AiTools.cpp
    src/ui/editor/TextTools.cpp
    src/ui/editor/ScintillaDocument.h
    src/ui/editor/ScintillaDocument.cpp
    src/ui/editor/DocumentSelection.cpp
    src/ui/editor/DocumentPersistence.cpp
    src/ui/editor/DocumentSearch.cpp
    src/ui/editor/TextAnnotations.cpp
    src/ui/editor/SyntaxHighlighter.h
    src/ui/editor/SyntaxHighlighter.cpp
    src/ui/editor/FileOpenQueue.h
    src/ui/editor/FileOpenQueue.cpp
    src/ui/editor/ScintillaEditorView.h
    src/ui/editor/ScintillaEditorView.cpp
    src/ui/editor/SearchHighlights.cpp
    src/ui/editor/PagedScroll.cpp
    src/ui/editor/EditorInput.cpp
    src/ui/widgets/FindReplaceBar.h
    src/ui/widgets/FindReplaceBar.cpp
    src/ui/widgets/FindMatchCount.cpp
    src/ui/widgets/FindTabs.cpp
    src/ui/widgets/ReplaceActions.cpp
    src/ui/widgets/ExternalChangeBanner.h
    src/ui/widgets/ExternalChangeBanner.cpp
    src/ui/widgets/StatusBarController.h
    src/ui/widgets/StatusBarController.cpp
    src/ui/widgets/QtUserInteraction.h
    src/ui/widgets/QtUserInteraction.cpp
    src/ui/ai/AiProposalPane.h
    src/ui/ai/AiProposalPane.cpp
    src/ui/ai/AiChatPane.h
    src/ui/ai/AiChatPane.cpp
    src/ui/ai/ChatHistory.cpp
    src/ui/ai/AiSidebar.h
    src/ui/ai/AiSidebar.cpp
    src/ui/dialogs/IPreferencesPage.h
    src/ui/dialogs/FilesPrefsPage.h
    src/ui/dialogs/FilesPrefsPage.cpp
    src/ui/dialogs/EditorPrefsPage.h
    src/ui/dialogs/EditorPrefsPage.cpp
    src/ui/dialogs/AiShortcutsPrefsPage.h
    src/ui/dialogs/AiShortcutsPrefsPage.cpp
    src/ui/dialogs/PreferencesDialog.h
    src/ui/dialogs/PreferencesDialog.cpp
    src/ui/dialogs/AiSettingsDialog.h
    src/ui/dialogs/AiSettingsDialog.cpp
    src/ui/dialogs/RequestPreviewDialog.h
    src/ui/dialogs/RequestPreviewDialog.cpp
    src/ui/dialogs/TemplateManagerDialog.h
    src/ui/dialogs/TemplateManagerDialog.cpp
    src/ui/commands/CommandRegistry.h
    src/ui/commands/CommandRegistry.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    src/ui/WorkspaceController.h
    src/ui/WorkspaceController.cpp
    src/ui/WorkspaceRecovery.cpp
    src/ui/MainWindowCommands.cpp
    src/ui/MainWindowAi.cpp
    src/ui/MainWindowTabs.cpp
    src/ui/LocalFileDrop.h
    src/ui/MainWindowEvents.cpp
)

target_link_libraries(litetext_ui PUBLIC
    litetext_app
    scintilla_qt
    lexilla
    Qt6::Widgets
)

if(MSVC)
    target_compile_options(litetext_ui PRIVATE /W4)
endif()

# ============================================================================
# Main Desktop GUI executable (LiteText.exe)
# ============================================================================
add_executable(LiteText WIN32
    src/bootstrap/CliOptions.h
    src/bootstrap/CliOptions.cpp
    src/bootstrap/BenchHooks.h
    src/bootstrap/BenchHooks.cpp
    src/main.cpp
    $<$<BOOL:${WIN32}>:src/LiteText.rc>
)

if(WIN32)
    set_property(SOURCE src/LiteText.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/LiteText.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/LiteText.manifest")
endif()
target_link_libraries(LiteText PRIVATE litetext_ui)

if(MSVC)
    target_compile_options(LiteText PRIVATE /W4)
    # 便携包的 Qt 与运行库位于程序目录，系统依赖来自 System32。
    target_link_options(LiteText PRIVATE /MANIFEST:NO /DEPENDENTLOADFLAG:0xA00)
endif()

# ============================================================================
# Modular Automated Test Suite (Core / AI / Functional Integration & Regressions)
# ============================================================================
if(BUILD_TESTING)
enable_testing()
add_executable(LiteText_tests
    tests/MockAiServer.h
    tests/MockAiServer.cpp
    tests/CoreUnitTests.h
    tests/AiUnitTests.h
    tests/IntegrationTests.h
    tests/DraftTimingTests.cpp
    tests/DraftRecoveryTests.cpp
    tests/WindowTests.cpp
    tests/WorkspaceTests.cpp
    tests/SearchTests.cpp
    tests/AiEditingTests.cpp
    tests/AiServiceTests.cpp
    tests/PriorityRegressionTests.h
    tests/LanguageTests.h
    tests/LongLineTests.h
    tests/LongLineLayoutTests.cpp
    tests/PhaseTwoTests.h
    tests/TextStylesTests.cpp
    tests/PagedEditingTests.cpp
    tests/EditingToolsTests.cpp
    tests/CompletionTests.cpp
    tests/PhaseThreeTests.h
    tests/DataTests.cpp
    tests/DataUiTests.cpp
    tests/DataReviewTests.cpp
    src/bootstrap/CliOptions.cpp
    tests/PhaseFourTests.h
    tests/PagedIndexTests.cpp
    tests/LargeFileOpsTests.cpp
    tests/LargeFileUiTests.cpp
    tests/PagedSafetyTests.cpp
    tests/IntegrityTests.cpp
    tests/MediumRegressionTests.cpp
    tests/LowRegressionTests.cpp
    tests/ReviewAuditTests.cpp
    tests/AiDialogTests.cpp
    tests/ExternalOrderingTests.cpp
    tests/IssueRegressionTests.cpp
    tests/FindBarTests.h
    tests/ThemeTests.h
    tests/TestMain.cpp
)

target_link_libraries(LiteText_tests PRIVATE
    litetext_ui
    Qt6::Test
)
foreach(suite IN ITEMS core ai integration priority language longline findbar theme phase2 phase3 phase4)
    add_test(NAME LiteText_${suite} COMMAND LiteText_tests --suite ${suite} -o -,txt -o ${suite}-results.txt,txt)
    set_tests_properties(LiteText_${suite} PROPERTIES TIMEOUT 120
        ENVIRONMENT "QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins/platforms")
endforeach()
endif()

# ============================================================================
# Standalone Performance Benchmark Suite (P01-P07)
# ============================================================================
if(LITETEXT_BUILD_BENCHMARKS)
add_executable(LiteText_data_bench bench/DataBench.cpp)
target_link_libraries(LiteText_data_bench PRIVATE litetext_ui)

add_executable(LiteText_large_bench bench/LargeFileBench.cpp)
target_link_libraries(LiteText_large_bench PRIVATE litetext_ui)

add_executable(LiteText_bench
    tests/MockAiServer.h
    tests/MockAiServer.cpp
    bench/BenchMain.cpp
    bench/Benchmarks.h
    bench/BenchSupport.h
    bench/BenchSupport.cpp
    bench/ProcessBench.cpp
    bench/InteractionBench.cpp
    bench/DocumentBench.cpp
    bench/ScrollBench.h
    bench/ScrollBench.cpp
)

target_include_directories(LiteText_bench PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(LiteText_bench PRIVATE
    litetext_ui
    Qt6::Test
)
if(BUILD_TESTING)
    foreach(value IN ITEMS 0 -1 invalid)
        add_test(NAME BenchRejectCycles_${value} COMMAND "${CMAKE_COMMAND}"
            "-DPROGRAM=$<TARGET_FILE:LiteText_bench>" "-DVALUE=${value}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check-bench-argument.cmake")
        set_tests_properties(BenchRejectCycles_${value} PROPERTIES TIMEOUT 10
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins/platforms")
    endforeach()
endif()
endif()

if(MSVC)
    foreach(target IN ITEMS LiteText_tests LiteText_bench LiteText_data_bench LiteText_large_bench)
        if(TARGET ${target})
            target_compile_options(${target} PRIVATE /W4)
        endif()
    endforeach()
endif()
