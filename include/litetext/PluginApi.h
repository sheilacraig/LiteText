#pragma once

#include <cstdint>

// LiteText Phase 1 Plugin Interface Declaration (ABI v1.0)
// Note: Phase 1 declares the binary interface contract only.
// Plugin loading, installation, updating, and management UI are intentionally out of scope.

#ifdef __cplusplus
extern "C" {
#endif

constexpr uint32_t LITETEXT_PLUGIN_API_VERSION_MAJOR = 1;
constexpr uint32_t LITETEXT_PLUGIN_API_VERSION_MINOR = 0;

struct LiteTextCommandDescriptor {
    const char* id;              // Stable UTF-8 identifier, e.g. "sample.command"
    const char* displayName;     // UTF-8 display label
    const char* defaultShortcut; // Optional default shortcut string (may be null)
};

struct LiteTextDocumentEventInfo {
    uint64_t docId;
    uint64_t contentVersion;
    const char* filePathUtf8;    // Empty string for untitled documents
    bool hasBom;
    bool isReadOnly;
};

struct LiteTextPluginDescriptor {
    uint32_t apiVersionMajor;
    uint32_t apiVersionMinor;
    const char* pluginId;
    const char* name;
    const char* version;
    const LiteTextCommandDescriptor* commands;
    uint32_t commandCount;

    void (*onDocumentOpened)(const LiteTextDocumentEventInfo* info);
    void (*onDocumentSaved)(const LiteTextDocumentEventInfo* info);
    void (*onDocumentClosed)(uint64_t docId);
};

#ifdef __cplusplus
}
#endif
