cmake_minimum_required(VERSION 3.24)
project(LiteText VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Default to bundled Qt 6.8.3 if CMAKE_PREFIX_PATH not explicitly passed
if(NOT CMAKE_PREFIX_PATH AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/qt/6.8.3/msvc2022_64")
    list(APPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/third_party/qt/6.8.3/msvc2022_64")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Core5Compat Test)

if(MSVC)
    add_compile_options(/utf-8 /permissive- /EHsc)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

include(cmake/scintilla.cmake)
include(cmake/lexilla.cmake)

# ============================================================================
# Layer 1: litetext_core (Pure core: Qt6::Core + Win32 only — ZERO Gui/Network)
# ============================================================================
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
    src/core/document/IEditorView.h
    src/core/io/AtomicFileWriter.h
    src/core/io/AtomicFileWriter.cpp
    src/core/io/Utf8Validator.h
    src/core/io/Utf8Validator.cpp
    src/core/io/PagedFile.cpp
    src/core/io/LargeFileOps.h
    src/core/io/LargeFileOps.cpp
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
    src/core/text/GraphemeUtils.h
    src/core/text/GraphemeUtils.cpp
    src/core/text/TextLanguage.h
    src/core/text/TextLanguage.cpp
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

target_link_libraries(litetext_core PUBLIC Qt6::Core PRIVATE scintilla_unicode Qt6::Core5Compat)

if(WIN32)
    target_link_libraries(litetext_core PUBLIC psapi crypt32 iphlpapi ws2_32)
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
    src/app/IEditorHost.h
    src/app/DocumentManager.h
    src/app/DocumentManager.cpp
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
    src/ui/data/TableWindow.cpp
    src/ui/data/DataTools.cpp
    src/ui/data/LargeFileTools.cpp
    src/ui/data/SearchPanel.cpp
    src/ui/data/Assistant.cpp
    src/ui/theme/ThemePalette.h
    src/ui/theme/ThemeManager.h
    src/ui/theme/ThemeManager.cpp
    src/ui/theme/DiffHtmlRenderer.h
    src/ui/theme/DiffHtmlRenderer.cpp
    src/ui/icons/IconId.h
    src/ui/icons/AppIcons.h
    src/ui/icons/AppIcons.cpp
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
    src/ui/editor/TextAnnotations.cpp
    src/ui/editor/SyntaxHighlighter.h
    src/ui/editor/SyntaxHighlighter.cpp
    src/ui/editor/FileOpenQueue.h
    src/ui/editor/FileOpenQueue.cpp
    src/ui/editor/ScintillaEditorView.h
    src/ui/editor/ScintillaEditorView.cpp
    src/ui/widgets/FindReplaceBar.h
    src/ui/widgets/FindReplaceBar.cpp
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

target_link_libraries(LiteText PRIVATE litetext_ui)

if(MSVC)
    target_compile_options(LiteText PRIVATE /W4)
endif()

# ============================================================================
# Modular Automated Test Suite (Core / AI / Functional Integration & Regressions)
# ============================================================================
enable_testing()
add_executable(LiteText_tests
    tests/MockAiServer.h
    tests/MockAiServer.cpp
    tests/CoreUnitTests.h
    tests/AiUnitTests.h
    tests/IntegrationTests.h
    tests/PriorityRegressionTests.h
    tests/LanguageTests.h
    tests/LongLineTests.h
    tests/PhaseTwoTests.h
    tests/PhaseThreeTests.h
    tests/PhaseFourTests.h
    tests/FindBarTests.h
    tests/ThemeTests.h
    tests/TestMain.cpp
)

target_link_libraries(LiteText_tests PRIVATE
    litetext_ui
    Qt6::Test
)
add_test(NAME AllTests COMMAND LiteText_tests -o -,txt)
set_tests_properties(AllTests PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins/platforms"
)

# ============================================================================
# Standalone Performance Benchmark Suite (P01-P07)
# ============================================================================
add_executable(LiteText_data_bench bench/DataBench.cpp)
target_link_libraries(LiteText_data_bench PRIVATE litetext_ui)

add_executable(LiteText_large_bench bench/LargeFileBench.cpp)
target_link_libraries(LiteText_large_bench PRIVATE litetext_ui)

add_executable(LiteText_bench
    tests/MockAiServer.h
    tests/MockAiServer.cpp
    bench/BenchMain.cpp
    bench/ScrollBench.h
    bench/ScrollBench.cpp
)

target_include_directories(LiteText_bench PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(LiteText_bench PRIVATE
    litetext_ui
    Qt6::Test
)
