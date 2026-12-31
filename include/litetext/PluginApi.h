#pragma once

#include <stdint.h>

#ifdef _WIN32
#define LITETEXT_CALL __cdecl
#else
#define LITETEXT_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

// 宿主先核对主版本和结构体大小。描述符与字符串归插件所有，卸载前保持有效。
#define LITETEXT_PLUGIN_API_VERSION_MAJOR 3u
#define LITETEXT_PLUGIN_API_VERSION_MINOR 0u

typedef struct LiteTextCommandDescriptor {
    uint32_t structSize;
    const char* id;
    const char* displayName;
    const char* defaultShortcut;
} LiteTextCommandDescriptor;

#define LITETEXT_DOCUMENT_HAS_BOM 1u
#define LITETEXT_DOCUMENT_READ_ONLY 2u

typedef struct LiteTextDocumentEventInfo {
    uint32_t structSize;
    uint64_t docId;
    uint64_t contentVersion;
    const char* filePathUtf8;
    uint32_t flags;
    uint32_t reserved;
} LiteTextDocumentEventInfo;

typedef struct LiteTextPluginDescriptor {
    uint32_t apiVersionMajor;
    uint32_t apiVersionMinor;
    uint32_t structSize;
    const char* pluginId;
    const char* name;
    const char* version;
    const LiteTextCommandDescriptor* const* commands;
    uint32_t commandCount;
    void* userData;
    void (LITETEXT_CALL *onDocumentOpened)(void* userData, const LiteTextDocumentEventInfo* info);
    void (LITETEXT_CALL *onDocumentSaved)(void* userData, const LiteTextDocumentEventInfo* info);
    void (LITETEXT_CALL *onDocumentClosed)(void* userData, uint64_t docId);
    // 命令返回零表示成功。宿主在其余回调结束后调用一次 onUnload，之后不再访问插件。
    int32_t (LITETEXT_CALL *executeCommand)(void* userData, const char* commandId, uint64_t docId);
    void (LITETEXT_CALL *onUnload)(void* userData);
} LiteTextPluginDescriptor;

#ifdef __cplusplus
}
#endif
