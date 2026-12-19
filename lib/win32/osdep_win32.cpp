// SPDX-License-Identifier: LGPL
/* Windows backend using the signed PawnIO RyzenSMU module. */
extern "C" {
#include "../nb_smu_ops.h"
}

#include <cstdlib>
#include <cstring>
#include <vector>
#include <cwchar>

#include <Windows.h>
#include <winreg.h>

typedef HRESULT (WINAPI *pawnio_version_fn)(PULONG);
typedef HRESULT (WINAPI *pawnio_open_fn)(PHANDLE);
typedef HRESULT (WINAPI *pawnio_load_fn)(HANDLE, const UCHAR *, SIZE_T);
typedef HRESULT (WINAPI *pawnio_execute_fn)(HANDLE, PCSTR, const ULONG64 *, SIZE_T,
	PULONG64, SIZE_T, PSIZE_T);
typedef HRESULT (WINAPI *pawnio_close_fn)(HANDLE);

static bool succeeded(HRESULT status) {
	return SUCCEEDED(status);
}

static int lock_pci(os_access_obj_t *obj) {
	DWORD wait = WaitForSingleObject(obj->pci_mutex, 10000);
	return wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED ? 0 : -1;
}

static HRESULT execute_ioctl(os_access_obj_t *obj, const char *name,
	const ULONG64 *input, SIZE_T input_size, ULONG64 *output, SIZE_T output_size,
	SIZE_T expected_output) {
	pawnio_execute_fn execute = reinterpret_cast<pawnio_execute_fn>(
		GetProcAddress(obj->pawnio_library, "pawnio_execute"));
	SIZE_T returned = 0;
	if (!execute)
		return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
	if (lock_pci(obj) != 0)
		return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
	HRESULT status = execute(obj->pawnio_executor, name, input, input_size,
		output, output_size, &returned);
	ReleaseMutex(obj->pci_mutex);
	if (succeeded(status) && returned != expected_output)
		return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
	return status;
}

static bool get_module_directory(wchar_t *path, DWORD count) {
	HMODULE module = NULL;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
		GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&init_os_access_obj), &module))
		return false;
	DWORD length = GetModuleFileNameW(module, path, count);
	if (!length || length >= count)
		return false;
	wchar_t *slash = wcsrchr(path, L'\\');
	wchar_t *forward_slash = wcsrchr(path, L'/');
	if (forward_slash && (!slash || forward_slash > slash))
		slash = forward_slash;
	if (!slash)
		return false;
	slash[1] = L'\0';
	return true;
}

static bool get_pawnio_library_path(wchar_t *path, DWORD count) {
	HKEY key;
	DWORD type = 0, bytes = count * sizeof(wchar_t);
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PawnIO",
		0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
		LONG result = RegQueryValueExW(key, L"InstallLocation", NULL, &type,
			reinterpret_cast<LPBYTE>(path), &bytes);
		RegCloseKey(key);
		if (result == ERROR_SUCCESS && type == REG_SZ && path[0]) {
			size_t length = wcslen(path);
			if (length + 20 <= count) {
				if (path[length - 1] != L'\\' && path[length - 1] != L'/')
					wcscat_s(path, count, L"\\");
				wcscat_s(path, count, L"PawnIOLib.dll");
				return true;
			}
		}
	}
	DWORD length = GetEnvironmentVariableW(L"ProgramFiles", path, count);
	if (!length || length >= count)
		return false;
	return wcscat_s(path, count, L"\\PawnIO\\PawnIOLib.dll") == 0;
}

static bool load_module_blob(os_access_obj_t *obj) {
	wchar_t path[MAX_PATH];
	if (!get_module_directory(path, MAX_PATH))
		return false;
	const size_t length = wcslen(path);
	const wchar_t filename[] = L"RyzenSMU.bin";
	if (length + sizeof(filename) / sizeof(filename[0]) > MAX_PATH)
		return false;
	wcscat_s(path, MAX_PATH, filename);
	HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return false;
	LARGE_INTEGER size;
	if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
		size.QuadPart > 16 * 1024 * 1024) {
		CloseHandle(file);
		return false;
	}
	std::vector<UCHAR> blob(static_cast<size_t>(size.QuadPart));
	DWORD bytes_read = 0;
	bool read_ok = ReadFile(file, blob.data(), static_cast<DWORD>(blob.size()),
		&bytes_read, NULL) && bytes_read == blob.size();
	CloseHandle(file);
	if (!read_ok)
		return false;
	pawnio_load_fn load = reinterpret_cast<pawnio_load_fn>(
		GetProcAddress(obj->pawnio_library, "pawnio_load"));
	return load && succeeded(load(obj->pawnio_executor, blob.data(), blob.size()));
}

extern "C" {

os_access_obj_t *init_os_access_obj() {
	os_access_obj_t *obj = static_cast<os_access_obj_t *>(calloc(1, sizeof(*obj)));
	pawnio_version_fn version = NULL;
	pawnio_open_fn open = NULL;
	ULONG version_number = 0;
	if (!obj)
		return NULL;
	wchar_t library_path[MAX_PATH];
	if (!get_pawnio_library_path(library_path, MAX_PATH)) {
		DBG("Unable to locate installed PawnIOLib.dll\n");
		goto failed;
	}
	obj->pawnio_library = LoadLibraryW(library_path);
	if (!obj->pawnio_library) {
		DBG("Unable to load installed PawnIOLib.dll\n");
		goto failed;
	}
	version = reinterpret_cast<pawnio_version_fn>(
		GetProcAddress(obj->pawnio_library, "pawnio_version"));
	open = reinterpret_cast<pawnio_open_fn>(
		GetProcAddress(obj->pawnio_library, "pawnio_open"));
	if (!version || !open) {
		DBG("PawnIOLib is missing required exports\n");
		goto failed;
	}
	if (!succeeded(version(&version_number)) ||
		!succeeded(open(&obj->pawnio_executor)) || !obj->pawnio_executor) {
		DBG("Unable to open PawnIO executor\n");
		goto failed;
	}
	obj->pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
	if (!obj->pci_mutex) {
		DBG("Unable to create/access Global\\Access_PCI mutex\n");
		goto failed;
	}
	if (!load_module_blob(obj)) {
		DBG("Unable to load RyzenSMU.bin through PawnIO\n");
		goto failed;
	}
	obj->pm_table = static_cast<uint8_t *>(malloc(0x1000));
	if (!obj->pm_table)
		goto failed;
	obj->pm_table_size = 0x1000;
	return obj;

failed:
	free_os_access_obj(obj);
	return NULL;
}

void free_os_access_obj(os_access_obj_t *obj) {
	if (!obj)
		return;
	if (obj->pawnio_executor && obj->pawnio_library) {
		pawnio_close_fn close = reinterpret_cast<pawnio_close_fn>(
			GetProcAddress(obj->pawnio_library, "pawnio_close"));
		if (close)
			close(obj->pawnio_executor);
	}
	if (obj->pci_mutex)
		CloseHandle(obj->pci_mutex);
	if (obj->pawnio_library)
		FreeLibrary(obj->pawnio_library);
	free(obj->pm_table);
	free(obj);
}

uint32_t smn_reg_read(const os_access_obj_t *const_obj, const uint32_t addr) {
	os_access_obj_t *obj = const_cast<os_access_obj_t *>(const_obj);
	ULONG64 input = addr, output = 0;
	HRESULT status = execute_ioctl(obj, "ioctl_read_smu_register",
		&input, 1, &output, 1, 1);
	if (!succeeded(status)) {
		obj->last_error = static_cast<uint32_t>(status);
		return 0;
	}
	return static_cast<uint32_t>(output);
}

void smn_reg_write(const os_access_obj_t *const_obj, const uint32_t addr,
	const uint32_t data) {
	os_access_obj_t *obj = const_cast<os_access_obj_t *>(const_obj);
	ULONG64 input[2] = { addr, data };
	HRESULT status = execute_ioctl(obj, "ioctl_write_smu_register",
		input, 2, NULL, 0, 0);
	if (!succeeded(status))
		obj->last_error = static_cast<uint32_t>(status);
}

int init_mem_obj(os_access_obj_t *obj, uintptr_t physAddr) {
	ULONG64 output[2] = { 0, 0 };
	(void)physAddr;
	if (!obj || !obj->pawnio_executor)
		return -1;
	HRESULT status = execute_ioctl(obj, "ioctl_resolve_pm_table",
		NULL, 0, output, 2, 2);
	if (!succeeded(status) || !output[1]) {
		obj->last_error = static_cast<uint32_t>(status);
		DBG("PawnIO PM table resolution failed\n");
		return -1;
	}
	obj->table_addr = output[1];
	return 0;
}

int copy_pm_table(const os_access_obj_t *const_obj, void *buffer, const size_t size) {
	os_access_obj_t *obj = const_cast<os_access_obj_t *>(const_obj);
	ULONG64 resolution[2] = { 0, 0 };
	ULONG64 output[0x1000 / sizeof(ULONG64)];
	if (!obj || !buffer || !size || size > obj->pm_table_size)
		return -1;
	if (lock_pci(obj) != 0)
		return -1;
	HRESULT status = S_OK;
	size_t qwords = (size + sizeof(ULONG64) - 1) / sizeof(ULONG64);
	if (qwords > sizeof(output) / sizeof(output[0]))
		status = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
	if (succeeded(status) && !obj->table_addr) {
		status = execute_ioctl(obj, "ioctl_resolve_pm_table",
			NULL, 0, resolution, 2, 2);
		if (succeeded(status) && resolution[1])
			obj->table_addr = resolution[1];
		else if (succeeded(status))
			status = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
	}
	if (succeeded(status))
		status = execute_ioctl(obj, "ioctl_read_pm_table", NULL, 0,
			output, qwords, qwords);
	if (!succeeded(status)) {
		obj->table_addr = 0;
		status = execute_ioctl(obj, "ioctl_resolve_pm_table",
			NULL, 0, resolution, 2, 2);
		if (succeeded(status) && resolution[1]) {
			obj->table_addr = resolution[1];
			status = execute_ioctl(obj, "ioctl_read_pm_table", NULL, 0,
				output, qwords, qwords);
		} else if (succeeded(status)) {
			status = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
		}
	}
	ReleaseMutex(obj->pci_mutex);
	if (!succeeded(status)) {
		obj->last_error = static_cast<uint32_t>(status);
		return -1;
	}
	memcpy(buffer, output, size);
	return 0;
}

int compare_pm_table(const os_access_obj_t *obj, const void *buffer, const size_t size) {
	os_access_obj_t *mutable_obj = const_cast<os_access_obj_t *>(obj);
	if (size > mutable_obj->pm_table_size ||
		copy_pm_table(obj, mutable_obj->pm_table, size) != 0)
		return -1;
	return memcmp(buffer, mutable_obj->pm_table, size) == 0 ? 0 : 1;
}

int smu_transaction_begin(os_access_obj_t *obj) {
	return obj && obj->pci_mutex && lock_pci(obj) == 0 ? 0 : -1;
}

void smu_transaction_end(os_access_obj_t *obj) {
	if (obj && obj->pci_mutex)
		ReleaseMutex(obj->pci_mutex);
}

bool is_using_smu_driver() {
	return false;
}

}
