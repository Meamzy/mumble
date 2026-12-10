#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <msi.h>
#include <sddl.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "PatchPayload.h"

namespace {

using std::filesystem::path;

constexpr wchar_t installerOptions[] = L"REBOOT=ReallySuppress MSIRESTARTMANAGERCONTROL=DisableShutdown";

struct SetupError {
	std::wstring message;
};

struct CloseFile {
	void operator()(HANDLE file) const { CloseHandle(file); }
};

using File = std::unique_ptr<void, CloseFile>;
using LocalMemory = std::unique_ptr<void, decltype(&LocalFree)>;

[[noreturn]] void fail(const wchar_t *message, DWORD code) {
	throw SetupError{ std::wstring(message) + L" (" + std::to_wstring(code) + L")." };
}

File openFile(HANDLE handle, const wchar_t *message) {
	if (handle == INVALID_HANDLE_VALUE) {
		fail(message, GetLastError());
	}
	return File(handle);
}

bool trustedSid(PSID sid, PSID installer) {
	return sid && (IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid)
				   || EqualSid(sid, installer));
}

DWORD attributes(const path &entry) {
	DWORD result = GetFileAttributesW(entry.c_str());
	if (result == INVALID_FILE_ATTRIBUTES && GetLastError() != ERROR_FILE_NOT_FOUND
		&& GetLastError() != ERROR_PATH_NOT_FOUND) {
		fail(L"Could not inspect a Mumble file", GetLastError());
	}
	return result;
}

void verifyPath(const path &entry, bool directory, bool ancestor = false) {
	const DWORD flags = attributes(entry);
	if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)
		|| static_cast<bool>(flags & FILE_ATTRIBUTE_DIRECTORY) != directory) {
		throw SetupError{ L"Setup requires regular files and folders in the Mumble installation." };
	}

	PSID installer = nullptr;
	if (!ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &installer)) {
		fail(L"Could not resolve the Windows installer service identity", GetLastError());
	}
	LocalMemory installerMemory(installer, LocalFree);
	PSID owner = nullptr;
	PACL acl = nullptr;
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	DWORD status = GetNamedSecurityInfoW(entry.c_str(), SE_FILE_OBJECT,
		OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &acl, nullptr, &descriptor);
	LocalMemory descriptorMemory(descriptor, LocalFree);
	if (status != ERROR_SUCCESS) {
		fail(L"Could not verify the Mumble file permissions", status);
	}
	if (!acl || !trustedSid(owner, installer)) {
		throw SetupError{ L"Setup requires an administrator-managed Mumble installation." };
	}

	const DWORD replace = DELETE | WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD;
	const DWORD deniedRights = ancestor ? replace : replace | FILE_WRITE_DATA | FILE_APPEND_DATA
												 | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA;
	GENERIC_MAPPING mapping{ FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS };
	for (DWORD index = 0; index < acl->AceCount; ++index) {
		void *ace = nullptr;
		if (!GetAce(acl, index, &ace)) {
			fail(L"Could not read the Mumble file permissions", GetLastError());
		}
		auto *header = static_cast<ACE_HEADER *>(ace);
		if ((header->AceFlags & INHERIT_ONLY_ACE) || header->AceType == ACCESS_DENIED_ACE_TYPE) {
			continue;
		}
		if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
			throw SetupError{ L"Setup could not verify the permissions of a Mumble file or folder." };
		}
		auto *allow = static_cast<ACCESS_ALLOWED_ACE *>(ace);
		DWORD mask = allow->Mask;
		MapGenericMask(&mask, &mapping);
		if ((mask & deniedRights) && !trustedSid(&allow->SidStart, installer)) {
			throw SetupError{ L"Setup cannot use a Mumble file or folder writable by other users." };
		}
	}
}

path locateInstallation() {
	wchar_t *folder = nullptr;
	const HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &folder);
	std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folderMemory(folder, CoTaskMemFree);
	if (FAILED(result)) {
		fail(L"Could not locate Program Files", static_cast<DWORD>(result));
	}
	const path programFiles(folder);
	const path mumble = programFiles / L"Mumble";
	const path client = mumble / L"client";
	for (const auto &file : payloadFiles) {
		wchar_t actual[1024]{};
		DWORD size = ARRAYSIZE(actual);
		const path expected = client / file.name;
		if (MsiGetComponentPathExW(productCode, file.component, nullptr, MSIINSTALLCONTEXT_MACHINE, actual, &size)
				!= INSTALLSTATE_LOCAL
			|| CompareStringOrdinal(actual, -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL) {
			throw SetupError{ L"This setup supports the official 64-bit Mumble 1.5.939 installation in Program Files. "
				L"Check your version in Help > About Mumble." };
		}
	}
	for (path ancestor = programFiles.parent_path(); !ancestor.empty();) {
		verifyPath(ancestor, true, true);
		if (ancestor == ancestor.parent_path()) {
			break;
		}
		ancestor = ancestor.parent_path();
	}
	verifyPath(programFiles, true);
	verifyPath(mumble, true);
	verifyPath(client, true);
	return client;
}

void requireMachineInstallation() {
	// Windows Installer can search per-user products before the machine product.
	wchar_t installedProduct[39]{};
	MSIINSTALLCONTEXT context = MSIINSTALLCONTEXT_NONE;
	if (MsiEnumProductsExW(productCode, nullptr, MSIINSTALLCONTEXT_ALL, 0, installedProduct, &context, nullptr, nullptr)
			!= ERROR_SUCCESS
		|| context != MSIINSTALLCONTEXT_MACHINE
		|| MsiEnumProductsExW(productCode, nullptr, MSIINSTALLCONTEXT_ALL, 1, installedProduct, nullptr, nullptr, nullptr)
			!= ERROR_NO_MORE_ITEMS) {
		throw SetupError{ L"Setup requires a single machine-wide Mumble installation." };
	}
}

std::wstring sha256(const path &entry) {
	File file = openFile(CreateFileW(entry.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
		FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr), L"Could not read a Mumble file");
	BCRYPT_HASH_HANDLE handle = nullptr;
	if (const NTSTATUS status = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &handle, nullptr, 0, nullptr, 0, 0);
		status < 0) {
		fail(L"Could not initialize SHA-256", static_cast<DWORD>(status));
	}
	std::unique_ptr<void, decltype(&BCryptDestroyHash)> hash(handle, BCryptDestroyHash);
	std::array<BYTE, 65536> buffer{};
	for (;;) {
		DWORD read = 0;
		if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
			fail(L"Could not read a Mumble file", GetLastError());
		}
		if (read == 0) {
			break;
		}
		if (const NTSTATUS status = BCryptHashData(hash.get(), buffer.data(), read, 0); status < 0) {
			fail(L"Could not calculate SHA-256", static_cast<DWORD>(status));
		}
	}
	std::array<BYTE, 32> digest{};
	if (const NTSTATUS status = BCryptFinishHash(hash.get(), digest.data(), static_cast<ULONG>(digest.size()), 0);
		status < 0) {
		fail(L"Could not finish SHA-256", static_cast<DWORD>(status));
	}
	constexpr wchar_t hex[] = L"0123456789abcdef";
	std::wstring result;
	for (BYTE value : digest) {
		result += hex[value >> 4];
		result += hex[value & 15];
	}
	return result;
}

bool filesMatch(const path &directory, const wchar_t *PayloadFile::*expected = &PayloadFile::oldHash) {
	for (const auto &file : payloadFiles) {
		const path entry = directory / file.name;
		if (attributes(entry) == INVALID_FILE_ATTRIBUTES) {
			return false;
		}
		verifyPath(entry, false);
		if (sha256(entry) != file.*expected) {
			return false;
		}
	}
	return true;
}

bool verifyArchive(const path &archive) {
	if (attributes(archive) == INVALID_FILE_ATTRIBUTES) {
		return false;
	}
	verifyPath(archive, true);
	if (!filesMatch(archive)) {
		throw SetupError{ L"The existing archived folder has a missing or different file. Setup preserved it." };
	}
	return true;
}

bool patchIsApplied(const wchar_t *code = patchCode) {
	wchar_t value[16]{};
	DWORD size = ARRAYSIZE(value);
	return MsiGetPatchInfoExW(code, productCode, nullptr, MSIINSTALLCONTEXT_MACHINE, L"State", value, &size)
			== ERROR_SUCCESS && std::wstring_view(value) == L"1";
}

bool mumbleIsRunning() {
	File processes = openFile(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), L"Could not check for running Mumble clients");
	PROCESSENTRY32W entry{};
	entry.dwSize = sizeof(entry);
	for (BOOL found = Process32FirstW(processes.get(), &entry); found; found = Process32NextW(processes.get(), &entry)) {
		if (CompareStringOrdinal(entry.szExeFile, -1, L"mumble.exe", -1, TRUE) == CSTR_EQUAL) {
			return true;
		}
	}
	return false;
}

LocalMemory protectedPermissions(bool directory) {
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	const wchar_t *sddl = directory ? L"O:BAD:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;FRFX;;;BU)"
									: L"O:BAD:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;FRFX;;;BU)";
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr)) {
		fail(L"Could not protect setup files", GetLastError());
	}
	return LocalMemory(descriptor, LocalFree);
}

void createDirectory(const path &directory) {
	LocalMemory descriptor = protectedPermissions(true);
	SECURITY_ATTRIBUTES security{ sizeof(security), descriptor.get(), FALSE };
	if (!CreateDirectoryW(directory.c_str(), &security)) {
		fail(L"Could not create the setup folder", GetLastError());
	}
}

File createFile(const path &entry) {
	LocalMemory descriptor = protectedPermissions(false);
	SECURITY_ATTRIBUTES security{ sizeof(security), descriptor.get(), FALSE };
	return openFile(CreateFileW(entry.c_str(), GENERIC_WRITE, 0, &security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr),
		L"Could not create a setup file");
}

void writeFile(HANDLE output, const void *data, DWORD size) {
	DWORD written = 0;
	if (!WriteFile(output, data, size, &written, nullptr) || written != size) {
		fail(L"Could not write a setup file", GetLastError());
	}
}

void flushFile(HANDLE file) {
	if (!FlushFileBuffers(file)) {
		fail(L"Could not finish writing a setup file", GetLastError());
	}
}

struct Staging {
	explicit Staging(const path &client) {
		GUID random{};
		const HRESULT result = CoCreateGuid(&random);
		if (FAILED(result)) {
			fail(L"Could not name the setup folder", static_cast<DWORD>(result));
		}
		wchar_t name[39]{};
		StringFromGUID2(random, name, ARRAYSIZE(name));
		root = client / (std::wstring(L".screen-share-setup-") + name);
		patch = root / L"ScreenShare.msp";
		originals = root / L"originals";
		createDirectory(root);
	}

	~Staging() {
		DeleteFileW(patch.c_str());
		for (const auto &file : payloadFiles) {
			DeleteFileW((originals / file.name).c_str());
		}
		RemoveDirectoryW(originals.c_str());
		RemoveDirectoryW(root.c_str());
	}

	path root;
	path patch;
	path originals;
};

void extractPatch(const path &patch) {
	HINSTANCE instance = GetModuleHandleW(nullptr);
	HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(101), RT_RCDATA);
	HGLOBAL data = resource ? LoadResource(instance, resource) : nullptr;
	const void *bytes = data ? LockResource(data) : nullptr;
	if (!bytes) {
		fail(L"Could not open the embedded update", GetLastError());
	}
	{
		File output = createFile(patch);
		writeFile(output.get(), bytes, SizeofResource(instance, resource));
		flushFile(output.get());
	}
	if (sha256(patch) != patchHash) {
		throw SetupError{ L"The update package failed its integrity check." };
	}
}

void archiveOriginals(const path &client, const Staging &staging, const path &archive) {
	if (verifyArchive(archive)) {
		return;
	}
	createDirectory(staging.originals);
	for (const auto &file : payloadFiles) {
		File input = openFile(CreateFileW((client / file.name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
			OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr), L"Could not read an original Mumble file");
		File output = createFile(staging.originals / file.name);
		std::array<BYTE, 65536> bytes{};
		for (;;) {
			DWORD read = 0;
			if (!ReadFile(input.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) {
				fail(L"Could not read an original Mumble file", GetLastError());
			}
			if (read == 0) {
				break;
			}
			writeFile(output.get(), bytes.data(), read);
		}
		flushFile(output.get());
	}
	verifyArchive(staging.originals);
	// Publish a complete backup with a same-volume rename that never replaces the existing folder.
	if (!MoveFileExW(staging.originals.c_str(), archive.c_str(), MOVEFILE_WRITE_THROUGH)) {
		const DWORD status = GetLastError();
		if (!verifyArchive(archive)) {
			fail(L"Could not save the original Mumble files", status);
		}
	}
}

bool confirmRemoval() {
	const TASKDIALOG_BUTTON buttons[] = { { IDOK, L"Remove Screen Share" }, { IDCANCEL, L"Close" } };
	TASKDIALOGCONFIG dialog{};
	dialog.cbSize = sizeof(dialog);
	dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
	dialog.pszWindowTitle = title;
	dialog.pszMainInstruction = L"Screen sharing is installed";
	dialog.pszContent = L"Remove the update to return to the original Mumble client.";
	dialog.pButtons = buttons;
	dialog.cButtons = ARRAYSIZE(buttons);
	dialog.nDefaultButton = IDCANCEL;
	int selected = IDCANCEL;
	const HRESULT result = TaskDialogIndirect(&dialog, &selected, nullptr, nullptr);
	if (FAILED(result)) {
		fail(L"Could not open the removal dialog", static_cast<DWORD>(result));
	}
	return selected == IDOK;
}

UINT restoreStock(const path &client, const wchar_t *code) {
	requireMachineInstallation();
	const INSTALLUILEVEL previous = MsiSetInternalUI(INSTALLUILEVEL_BASIC, nullptr);
	const UINT status = MsiRemovePatchesW(code, productCode, INSTALLTYPE_SINGLE_INSTANCE, installerOptions);
	MsiSetInternalUI(previous, nullptr);
	if (status == ERROR_INSTALL_USEREXIT || status == ERROR_SUCCESS_REBOOT_REQUIRED) {
		return status;
	}
	if (status != ERROR_SUCCESS && status != ERROR_UNKNOWN_PATCH) {
		fail(L"Windows Installer could not remove Screen Share", status);
	}
	if (patchIsApplied(code) || !filesMatch(client)) {
		throw SetupError{ L"Setup could not verify the original Mumble files after removal. Run the official Mumble installer to repair them." };
	}
	return ERROR_SUCCESS;
}

int removeUpdate(const path &client) {
	if (!confirmRemoval()) {
		return 0;
	}
	if (mumbleIsRunning()) {
		throw SetupError{ L"Exit Mumble, including its notification-area icon, and reopen setup to remove the update." };
	}
	const UINT status = restoreStock(client, patchCode);
	if (status == ERROR_SUCCESS_REBOOT_REQUIRED) {
		MessageBoxW(nullptr, L"Restart Windows to finish removing Screen Share.", title, MB_OK | MB_ICONINFORMATION);
	}
	if (status != ERROR_SUCCESS) {
		return status;
	}
	MessageBoxW(nullptr, L"Screen Share was removed. Open Mumble as usual.", title, MB_OK | MB_ICONINFORMATION);
	return 0;
}

int installUpdate(const path &client) {
	const path archive = client / L"archived";
	const std::wstring saved = L"\n\nOriginal files are in " + archive.wstring();
	const bool upgrading = patchIsApplied(previousPatchCode);
	if (!filesMatch(client, upgrading ? &PayloadFile::previousHash : &PayloadFile::oldHash)) {
		throw SetupError{ L"Setup could not verify the installed Mumble files. For an older Screen Share update, "
			L"open its setup and choose Remove Screen Share, then run this setup again." };
	}
	if (mumbleIsRunning()) {
		throw SetupError{ L"Exit Mumble, including its notification-area icon, and run setup again." };
	}

	const Staging staging(client);
	extractPatch(staging.patch);
	verifyArchive(archive);
	if (upgrading) {
		const UINT status = restoreStock(client, previousPatchCode);
		if (status == ERROR_SUCCESS_REBOOT_REQUIRED) {
			MessageBoxW(nullptr, L"Restart Windows, then run this setup again to finish the upgrade.", title, MB_OK | MB_ICONINFORMATION);
		}
		if (status != ERROR_SUCCESS) {
			return status;
		}
	}
	archiveOriginals(client, staging, archive);
	requireMachineInstallation();
	const INSTALLUILEVEL previous = MsiSetInternalUI(INSTALLUILEVEL_BASIC, nullptr);
	const UINT status = MsiApplyMultiplePatchesW(staging.patch.c_str(), productCode, installerOptions);
	MsiSetInternalUI(previous, nullptr);
	if (status == ERROR_SUCCESS_REBOOT_REQUIRED) {
		MessageBoxW(nullptr, (L"Restart Windows to finish the update." + saved).c_str(), title, MB_OK | MB_ICONINFORMATION);
		return status;
	}
	if (status != ERROR_SUCCESS) {
		if (upgrading && filesMatch(client)) {
			throw SetupError{ L"Mumble is back on its original files. The new update could not be applied ("
				+ std::to_wstring(status) + L"). Run setup again to retry." + saved };
		}
		throw SetupError{ L"Windows Installer could not apply the update (" + std::to_wstring(status) + L")." + saved };
	}
	if (!patchIsApplied() || !filesMatch(client, &PayloadFile::newHash)) {
		throw SetupError{ L"The updated files could not be verified. Reopen setup and choose Remove Screen Share." + saved };
	}
	MessageBoxW(nullptr, (L"Screen sharing is installed. Open Mumble as usual." + saved).c_str(), title, MB_OK | MB_ICONINFORMATION);
	return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
	if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
		return 1;
	}
	try {
		const path client = locateInstallation();
		return patchIsApplied() ? removeUpdate(client) : installUpdate(client);
	} catch (const SetupError &error) {
		MessageBoxW(nullptr, error.message.c_str(), title, MB_OK | MB_ICONERROR);
	} catch (const std::exception &) {
		MessageBoxW(nullptr, L"Setup encountered an unexpected error.", title, MB_OK | MB_ICONERROR);
	}
	return 1;
}
