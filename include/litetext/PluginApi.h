#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef _WIN32
#define LITETEXT_CALL __cdecl
#else
#define LITETEXT_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

// 回调增加上下文参数，布局不兼容旧版。宿主须先核对主版本和结构体大小。
#define LITETEXT_PLUGIN_API_VERSION_MAJOR 2u
#define LITETEXT_PLUGIN_API_VERSION_MINOR 0u

typedef struct LiteTextCommandDescriptor {
    uint32_t structSize;
    const char* id;
    const char* displayName;
    const char* defaultShortcut;
} LiteTextCommandDescriptor;

typedef struct LiteTextDocumentEventInfo {
    uint32_t structSize;
    uint64_t docId;
    uint64_t contentVersion;
    const char* filePathUtf8;
    bool hasBom;
    bool isReadOnly;
} LiteTextDocumentEventInfo;

typedef struct LiteTextPluginDescriptor {
    uint32_t apiVersionMajor;
    uint32_t apiVersionMinor;
    uint32_t structSize;
    const char* pluginId;
    const char* name;
    const char* version;
    const LiteTextCommandDescriptor* commands;
    uint32_t commandCount;
    void* userData;
    void (LITETEXT_CALL *onDocumentOpened)(void* userData, const LiteTextDocumentEventInfo* info);
    void (LITETEXT_CALL *onDocumentSaved)(void* userData, const LiteTextDocumentEventInfo* info);
    void (LITETEXT_CALL *onDocumentClosed)(void* userData, uint64_t docId);
} LiteTextPluginDescriptor;

#ifdef __cplusplus
}
#endif
