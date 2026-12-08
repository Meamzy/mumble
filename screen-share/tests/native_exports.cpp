// Check the public ABI without starting capture or connecting to a server.
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <iostream>
#include "../src/resources.h"

struct Version { int32_t major, minor, patch; };
struct String { const char* data; size_t size; bool needsReleasing; };
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 1;
    HMODULE library = LoadLibraryW(argv[1]);
    if (!library) { std::cerr << "LoadLibrary failed: " << GetLastError() << '\n'; return 1; }
    const char* required[] = {
        "mumble_init", "mumble_shutdown", "mumble_getName", "mumble_getAPIVersion",
        "mumble_registerAPIFunctions", "mumble_releaseResource", "mumble_getPluginFunctionsVersion",
        "mumble_onReceiveData", "mumble_onChannelEntered", "mumble_onServerDisconnected"
    };
    for (const char* name : required) {
        if (!GetProcAddress(library, name)) { std::cerr << "Missing export: " << name << '\n'; return 1; }
    }
    for (const int resourceID : {IDR_INDEX, IDR_STYLE, IDR_APP, IDR_SIGNALING, IDR_LIVE_PLAYER, IDR_RTC, IDR_CAPTURE,
                                 IDR_TALKING_ON, IDR_TALKING_WHISPER, IDR_TALKING_ALT, IDR_TALKING_MUTED,
                                 IDR_NOTICES, IDR_MUMBLE_LICENSE, IDR_JSON_LICENSE, IDR_WEBVIEW_LICENSE}) {
        const auto resource = FindResourceW(library, MAKEINTRESOURCEW(resourceID), RT_RCDATA);
        if (!resource || !SizeofResource(library, resource)) {
            std::cerr << "Missing embedded UI or license resource: " << resourceID << '\n'; return 1;
        }
    }
    const auto version = reinterpret_cast<Version(__cdecl*)()>(GetProcAddress(library, "mumble_getAPIVersion"))();
    const auto name = reinterpret_cast<String(__cdecl*)()>(GetProcAddress(library, "mumble_getName"))();
    if (version.major != 1 || version.minor != 2 || !name.data || name.needsReleasing
        || name.size != strlen("Mumble Screenshare") || memcmp(name.data, "Mumble Screenshare", name.size)) return 1;
    FreeLibrary(library);
    std::cout << "Native DLL loads and Mumble exports/metadata match the expected ABI.\n";
    return 0;
}
