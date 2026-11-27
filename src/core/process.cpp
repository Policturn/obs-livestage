/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "process.hpp"

#include <obs.h>

#include <windows.h>

#include <cstdio>
#include <random>

namespace livestage {

/* data root owned by livestage-core */
extern std::string g_data_root;

/* OBS and this plugin pass UTF-8 around; never widen a UTF-8 string byte by byte */
static std::wstring to_wide(const std::string &utf8)
{
	if (utf8.empty())
		return {};
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
	std::wstring wide(len > 1 ? (size_t)(len - 1) : 0, L'\0');
	if (len > 1)
		MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), len);
	return wide;
}

const std::string &bridge_token()
{
	static std::string token = [] {
		std::random_device seed;
		std::mt19937_64 rng(seed());
		char buf[33] = {};
		for (int i = 0; i < 4; i++)
			snprintf(buf + i * 8, 9, "%08llx", (unsigned long long)(rng() & 0xffffffffULL));
		return std::string(buf, 32);
	}();
	return token;
}

BridgeHandle spawn_bridge(const std::string &script_name, const std::string &config_json)
{
	if (g_data_root.empty())
		return nullptr;

	std::wstring cmd = L"node.exe \"" + to_wide(g_data_root) + L"\\bridge\\" +
			   to_wide(script_name) + L"\"";
	std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
	mutable_cmd.push_back(0);

	/* The bridge's configuration -- token, link, API key -- goes in through a
	 * pipe. The command line is listed by every process tool on the machine,
	 * so nothing secret belongs on it. */
	std::string input = config_json + "\n";
	HANDLE read_end = nullptr;
	HANDLE write_end = nullptr;
	SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
	if (!CreatePipe(&read_end, &write_end, &inherit, 0)) {
		blog(LOG_WARNING, "[livestage] spawn %s: pipe failed err=%lu",
		     script_name.c_str(), GetLastError());
		return nullptr;
	}
	SetHandleInformation(write_end, HANDLE_FLAG_INHERIT, 0); /* for us only */
	DWORD written = 0;
	bool fed = WriteFile(write_end, input.data(), (DWORD)input.size(), &written,
			     nullptr) &&
		   written == input.size();
	CloseHandle(write_end); /* the child reads its config and then EOF */
	if (!fed) {
		blog(LOG_WARNING, "[livestage] spawn %s: could not hand over the config",
		     script_name.c_str());
		CloseHandle(read_end);
		return nullptr;
	}

	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = read_end;
	/* Only the pipe may be inherited: no other handle of this process leaks
	 * into the bridge. */
	std::vector<uint8_t> attr_buf;
	SIZE_T attr_size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
	attr_buf.resize(attr_size);
	auto attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf.data();
	InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
	UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
				  &read_end, sizeof(read_end), nullptr, nullptr);

	PROCESS_INFORMATION pi{};
	BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
				 EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
				 nullptr, &si.StartupInfo, &pi);
	DWORD err = ok ? 0 : GetLastError();
	DeleteProcThreadAttributeList(attrs);
	CloseHandle(read_end); /* ours; the child holds its own copy now */
	if (!ok) {
		if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
			blog(LOG_ERROR, "[livestage] spawn %s: node.exe not found "
					"(install Node.js 18+ or put it on PATH), err=%lu",
			     script_name.c_str(), err);
		else
			blog(LOG_WARNING, "[livestage] spawn %s failed err=%lu",
			     script_name.c_str(), err);
		return nullptr;
	}
	CloseHandle(pi.hThread);
	/* the caller owns hProcess: that is what makes alive/kill exact */
	blog(LOG_INFO, "[livestage] spawned %s (pid=%lu)", script_name.c_str(),
	     pi.dwProcessId);
	return (BridgeHandle)pi.hProcess;
}

bool bridge_alive(BridgeHandle bridge)
{
	HANDLE h = (HANDLE)bridge;
	return h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
}

void kill_bridge(BridgeHandle bridge)
{
	HANDLE h = (HANDLE)bridge;
	if (!h)
		return;
	if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
		TerminateProcess(h, 0);
		WaitForSingleObject(h, 3000);
	}
	CloseHandle(h);
}

void bridge_release(BridgeHandle bridge)
{
	if (bridge)
		CloseHandle((HANDLE)bridge);
}

} // namespace livestage
