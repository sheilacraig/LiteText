# Build Scintilla 5.7.0 + Qt 6 ScintillaEditBase as a static library

set(SCINTILLA_DIR "${CMAKE_SOURCE_DIR}/third_party/scintilla")
if(NOT EXISTS "${SCINTILLA_DIR}/version.txt")
    include(FetchContent)
    message(STATUS "获取 Scintilla 5.7.0，离线构建可将源码解压到 third_party/scintilla")
    FetchContent_Declare(scintilla_source
        URL "https://www.scintilla.org/scintilla570.zip"
        URL_HASH SHA256=3c295e5d84694b35e5cb7094b78fad617fcc0287390935e381ec2b66d09bb32e
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    )
    FetchContent_MakeAvailable(scintilla_source)
    set(SCINTILLA_DIR "${scintilla_source_SOURCE_DIR}")
endif()
configure_file("${SCINTILLA_DIR}/License.txt" "${CMAKE_BINARY_DIR}/Scintilla-LICENSE.txt" COPYONLY)
set(SCINTILLA_QT_DIR "${SCINTILLA_DIR}/qt/ScintillaEditBase")

# Qt 默认在 endLayout 后释放字形缓存；随后逐字符 cursorToX 会重复排版。
# 生成本地适配源，不改动 third_party，确保重新获取依赖后仍应用同一修复。
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${SCINTILLA_DIR}/version.txt" "${SCINTILLA_QT_DIR}/PlatQt.cpp" "${SCINTILLA_DIR}/src/PositionCache.cxx")
file(STRINGS "${SCINTILLA_DIR}/version.txt" _litetext_version LIMIT_COUNT 1)
if(NOT _litetext_version STREQUAL "570")
    message(FATAL_ERROR "当前适配仅验证过 Scintilla 5.7.0，请先复核补丁锚点")
endif()
file(READ "${SCINTILLA_QT_DIR}/PlatQt.cpp" SCINTILLA_QT_PLATFORM)
set(SCINTILLA_LAYOUT_BEGIN "\ttlay.beginLayout();")
string(FIND "${SCINTILLA_QT_PLATFORM}" "${SCINTILLA_LAYOUT_BEGIN}" SCINTILLA_LAYOUT_OFFSET)
if(SCINTILLA_LAYOUT_OFFSET EQUAL -1)
    message(FATAL_ERROR "Scintilla Qt 排版源码已变化，请重新检查字形缓存适配")
endif()
string(REPLACE "${SCINTILLA_LAYOUT_BEGIN}" "\ttlay.setCacheEnabled(true);\n${SCINTILLA_LAYOUT_BEGIN}"
    SCINTILLA_QT_PLATFORM "${SCINTILLA_QT_PLATFORM}")
set(SCINTILLA_QT_PLATFORM_PATH "${CMAKE_CURRENT_BINARY_DIR}/scintilla/PlatQt.cpp")
file(CONFIGURE OUTPUT "${SCINTILLA_QT_PLATFORM_PATH}" CONTENT "@SCINTILLA_QT_PLATFORM@" @ONLY)

# 默认仅缓存不足 40 字节的字形测量，长行拆出的 100 字节片段无法命中。
# 覆盖控件已有的片段长度；缓存项数量不变，避免中文片段在每次编辑后重复测量。
file(READ "${SCINTILLA_DIR}/src/PositionCache.cxx" SCINTILLA_POSITION_CACHE)
set(SCINTILLA_CACHE_LIMIT "constexpr size_t maxCachedLength = 40;")
string(FIND "${SCINTILLA_POSITION_CACHE}" "${SCINTILLA_CACHE_LIMIT}" SCINTILLA_CACHE_OFFSET)
if(SCINTILLA_CACHE_OFFSET EQUAL -1)
    message(FATAL_ERROR "Scintilla 字形测量缓存源码已变化，请重新检查缓存适配")
endif()
string(REPLACE "${SCINTILLA_CACHE_LIMIT}" "constexpr size_t maxCachedLength = lengthStartSubdivision + 1;"
    SCINTILLA_POSITION_CACHE "${SCINTILLA_POSITION_CACHE}")
set(SCINTILLA_POSITION_CACHE_PATH "${CMAKE_CURRENT_BINARY_DIR}/scintilla/PositionCache.cxx")
file(CONFIGURE OUTPUT "${SCINTILLA_POSITION_CACHE_PATH}" CONTENT "@SCINTILLA_POSITION_CACHE@" @ONLY)

# 搜索后台与编辑器共用同一份 Unicode 折叠表，避免大小文件使用不同规则。
add_library(scintilla_unicode STATIC
    "${SCINTILLA_DIR}/src/CaseConvert.cxx"
    "${SCINTILLA_DIR}/src/UniConversion.cxx"
)
set_target_properties(scintilla_unicode PROPERTIES AUTOMOC OFF)
# 仅暴露匹配器所需的两个头文件，避免未打补丁的编辑器头参与下游查找。
set(UNICODE_HEADERS "${CMAKE_CURRENT_BINARY_DIR}/scintilla/unicode")
foreach(header CaseConvert.h UniConversion.h)
    configure_file("${SCINTILLA_DIR}/src/${header}" "${UNICODE_HEADERS}/${header}" COPYONLY)
endforeach()
target_include_directories(scintilla_unicode PUBLIC "${UNICODE_HEADERS}")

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
    "${SCINTILLA_POSITION_CACHE_PATH}"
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
    "${SCINTILLA_QT_PLATFORM_PATH}"
    "${SCINTILLA_QT_DIR}/PlatQt.h"
    "${SCINTILLA_QT_DIR}/ScintillaQt.cpp"
    "${SCINTILLA_QT_DIR}/ScintillaQt.h"
    "${SCINTILLA_QT_DIR}/ScintillaEditBase.cpp"
    "${SCINTILLA_QT_DIR}/ScintillaEditBase.h"
)

include("${CMAKE_CURRENT_LIST_DIR}/scintilla-long-lines.cmake")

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
    "${SCINTILLA_LONG_LINE_CORE_DIR}"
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
