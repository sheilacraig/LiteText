# 仅编译实际使用的词法模块；缺少本地源码时下载锁定版本。
set(LEXILLA_DIR "${CMAKE_SOURCE_DIR}/third_party/lexilla")
if(NOT EXISTS "${LEXILLA_DIR}/version.txt")
    include(FetchContent)
    FetchContent_Declare(lexilla_source
        URL "https://www.scintilla.org/lexilla552.zip"
        URL_HASH SHA256=e4fb8b6a6d7e855f2d6437996295ed4ec1a632254b43d4c33c711036150ed94a
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    )
    FetchContent_MakeAvailable(lexilla_source)
    set(LEXILLA_DIR "${lexilla_source_SOURCE_DIR}")
endif()
file(READ "${LEXILLA_DIR}/version.txt" LEXILLA_VERSION)
string(STRIP "${LEXILLA_VERSION}" LEXILLA_VERSION)
if(NOT LEXILLA_VERSION STREQUAL "552")
    message(FATAL_ERROR "当前适配固定使用 Lexilla 5.5.2，请检查 ${LEXILLA_DIR}")
endif()

file(GLOB LEXILLA_SUPPORT CONFIGURE_DEPENDS "${LEXILLA_DIR}/lexlib/*.cxx")
add_library(lexilla STATIC ${LEXILLA_SUPPORT}
    "${LEXILLA_DIR}/lexers/LexCPP.cxx"
    "${LEXILLA_DIR}/lexers/LexJSON.cxx"
    "${LEXILLA_DIR}/lexers/LexYAML.cxx"
    "${LEXILLA_DIR}/lexers/LexHTML.cxx"
    "${LEXILLA_DIR}/lexers/LexPython.cxx"
    "${LEXILLA_DIR}/lexers/LexSQL.cxx"
    "${LEXILLA_DIR}/lexers/LexCSS.cxx"
    "${LEXILLA_DIR}/lexers/LexMarkdown.cxx"
)
set_target_properties(lexilla PROPERTIES AUTOMOC OFF AUTOUIC OFF)
target_include_directories(lexilla PUBLIC "${LEXILLA_DIR}/include" "${LEXILLA_DIR}/lexlib"
    "${SCINTILLA_DIR}/include")
target_compile_definitions(lexilla PRIVATE LEXILLA_NO_EXPORT)
configure_file("${LEXILLA_DIR}/License.txt" "${CMAKE_BINARY_DIR}/Lexilla-LICENSE.txt" COPYONLY)
