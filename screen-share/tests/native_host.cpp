// Minimal ABI-compatible host to distinguish Mumble/Qt integration issues from
// failures of the embedded runtime under the Windows restricted token.
#include <windows.h>
#define MUMBLE_PLUGIN_NO_DEFAULT_FUNCTION_DEFINITIONS
#define EXTERNAL_MUMBLE_PLUGIN_FUNCTIONS_
#include <MumblePlugin.h>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 1;
    const auto library = LoadLibraryW(argv[1]);
    if (!library) return 2;
    const auto initialize = reinterpret_cast<mumble_error_t(__cdecl*)(mumble_plugin_id_t)>(GetProcAddress(library, "mumble_init"));
    const auto shutdown = reinterpret_cast<void(__cdecl*)()>(GetProcAddress(library, "mumble_shutdown"));
    const auto registerAPI = reinterpret_cast<void(__cdecl*)(void*)>(GetProcAddress(library, "mumble_registerAPIFunctions"));
    if (!initialize || !shutdown || !registerAPI) return 3;
    MumbleAPI table{};
    table.getActiveServerConnection = [](mumble_plugin_id_t, mumble_connection_t*) -> mumble_error_t { return MUMBLE_EC_NO_ACTIVE_CONNECTION; };
    registerAPI(&table);
    const auto result = initialize(1);
    std::cout << "Native host init: " << result << std::endl;
    if (result != MUMBLE_STATUS_OK) return 4;
    SetTimer(nullptr, 1, 120000, [](HWND, UINT, UINT_PTR, DWORD) { PostQuitMessage(0); });
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    shutdown(); FreeLibrary(library); return 0;
}
