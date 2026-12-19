# Build Scintilla 5.7.0 + Qt 6 ScintillaEditBase as a static library

set(SCINTILLA_DIR "${CMAKE_SOURCE_DIR}/third_party/scintilla")
set(SCINTILLA_QT_DIR "${SCINTILLA_DIR}/qt/ScintillaEditBase")

# 搜索后台与编辑器共用同一份 Unicode 折叠表，避免大小文件使用不同规则。
add_library(scintilla_unicode STATIC
    "${SCINTILLA_DIR}/src/CaseConvert.cxx"
    "${SCINTILLA_DIR}/src/UniConversion.cxx"
)
set_target_properties(scintilla_unicode PROPERTIES AUTOMOC OFF)
target_include_directories(scintilla_unicode PUBLIC "${SCINTILLA_DIR}/src")

set(SCINTILLA_CORE_SOURCES
    "${SCINTILLA_DIR}/src/AutoComplete.cxx"
    "${SCINTILLA_DIR}/src/CallTip.cxx"
    "${SCINTILLA_DIR}/src/CaseFolder.cxx"
    "${SCINTILLA_DIR}/src/CellBuffer.cxx"
    "${SCINTILLA_DIR}/src/ChangeHistory.cxx"
    "${SCINTILLA_DIR}/src/CharacterCategoryMap.cxx"
    "${SCINTILLA_DIR}/src/CharacterType.cxx"
    "${SCINTILLA_DIR}/src/CharClassify.cxx"
    "${SCINTILLA_DIR}/src/ContractionState.cxx"
    "${SCINTILLA_DIR}/src/DBCS.cxx"
    "${SCINTILLA_DIR}/src/Decoration.cxx"
    "${SCINTILLA_DIR}/src/Document.cxx"
    "${SCINTILLA_DIR}/src/EditModel.cxx"
    "${SCINTILLA_DIR}/src/Editor.cxx"
    "${SCINTILLA_DIR}/src/EditView.cxx"
    "${SCINTILLA_DIR}/src/Geometry.cxx"
    "${SCINTILLA_DIR}/src/Indicator.cxx"
    "${SCINTILLA_DIR}/src/KeyMap.cxx"
    "${SCINTILLA_DIR}/src/LineMarker.cxx"
    "${SCINTILLA_DIR}/src/MarginView.cxx"
    "${SCINTILLA_DIR}/src/PerLine.cxx"
    "${SCINTILLA_DIR}/src/PositionCache.cxx"
    "${SCINTILLA_DIR}/src/RESearch.cxx"
    "${SCINTILLA_DIR}/src/RunStyles.cxx"
    "${SCINTILLA_DIR}/src/ScintillaBase.cxx"
    "${SCINTILLA_DIR}/src/Selection.cxx"
    "${SCINTILLA_DIR}/src/Style.cxx"
    "${SCINTILLA_DIR}/src/UndoHistory.cxx"
    "${SCINTILLA_DIR}/src/UniqueString.cxx"
    "${SCINTILLA_DIR}/src/ViewStyle.cxx"
    "${SCINTILLA_DIR}/src/XPM.cxx"
)

set(SCINTILLA_QT_SOURCES
    "${SCINTILLA_QT_DIR}/PlatQt.cpp"
    "${SCINTILLA_QT_DIR}/PlatQt.h"
    "${SCINTILLA_QT_DIR}/ScintillaQt.cpp"
    "${SCINTILLA_QT_DIR}/ScintillaQt.h"
    "${SCINTILLA_QT_DIR}/ScintillaEditBase.cpp"
    "${SCINTILLA_QT_DIR}/ScintillaEditBase.h"
)

add_library(scintilla_qt STATIC
    ${SCINTILLA_CORE_SOURCES}
    ${SCINTILLA_QT_SOURCES}
)

set_target_properties(scintilla_qt PROPERTIES
    AUTOMOC ON
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
)

target_include_directories(scintilla_qt PUBLIC
    "${SCINTILLA_DIR}/include"
    "${SCINTILLA_DIR}/src"
    "${SCINTILLA_QT_DIR}"
)

target_compile_definitions(scintilla_qt
    PUBLIC
        SCINTILLA_QT=1
        SCINTILLA_STATIC=1
        EXPORT_IMPORT_API=
    PRIVATE
        $<$<CONFIG:Release>:NDEBUG=1>
)

if(MSVC)
    target_compile_options(scintilla_qt PRIVATE /W1 /utf-8 /EHsc)
endif()

target_link_libraries(scintilla_qt PUBLIC
    scintilla_unicode
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Core5Compat
)
