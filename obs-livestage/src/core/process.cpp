/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "process.hpp"

#include <obs.h>

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <vector>

namespace livestage {

/* data root owned by livestage-core */
extern std::string g_data_root;

static uint64_t steady_ms()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
			       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

/* OBS and this plugin pass UTF-8 around; never widen a UTF-8 string byte by byte */
static std::wstring to_wide(const std::string &utf8)
{
	if (utf8.empty())
		return {};
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
	std::wstring wide(len, L'\0');
	if (len)
		MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), wide.data(), len);
	return wide;
}

static std::string to_utf8(const std::wstring &wide)
{
	if (wide.empty())
		return {};
	int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
	std::string out(len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(), out.data(), len, nullptr, nullptr);
	return out;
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

/* ------------------------------------------------------------- node.exe */

/* The bridges rely on what Node ships built in: fetch and FormData since 18,
 * WebSocket since 22. On anything older they die on the first line, and all
 * the plugin would ever see is a bridge that keeps "connecting". So node is
 * looked up and asked for its version here, before anything is spawned. */
static constexpr int NODE_MIN_MAJOR = 22;

int node_min_major()
{
	return NODE_MIN_MAJOR;
}

static bool file_exists(const std::wstring &path)
{
	return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

/* PATH first, then the folders the usual installers put node in: OBS inherits
 * PATH when it starts, so a Node installed afterwards is only found there. */
static std::wstring find_node()
{
	wchar_t buf[MAX_PATH] = {};
	DWORD n = SearchPathW(nullptr, L"node.exe", nullptr, MAX_PATH, buf, nullptr);
	if (n > 0 && n < MAX_PATH)
		return buf;

	static const struct {
		const wchar_t *var;
		const wchar_t *rel;
	} places[] = {
		{L"ProgramFiles", L"\\nodejs\\node.exe"},
		{L"ProgramW6432", L"\\nodejs\\node.exe"},
		{L"LOCALAPPDATA", L"\\Programs\\nodejs\\node.exe"},
		{L"APPDATA", L"\\nvm\\node.exe"},
		{L"USERPROFILE", L"\\scoop\\shims\\node.exe"},
		{L"LOCALAPPDATA", L"\\Volta\\bin\\node.exe"},
		{L"LOCALAPPDATA", L"\\Microsoft\\WindowsApps\\node.exe"},
	};
	wchar_t value[MAX_PATH * 2] = {};
	for (const auto &place : places) {
		DWORD len = GetEnvironmentVariableW(place.var, value, (DWORD)(sizeof(value) / sizeof(value[0])));
		if (len == 0 || len >= sizeof(value) / sizeof(value[0]))
			continue;
		std::wstring exe = std::wstring(value) + place.rel;
		if (file_exists(exe))
			return exe;
	}
	return {};
}

/* Pipe endpoints and NUL are scoped to the launch. Only the process handle
 * is handed off to the bridge owner on success. */
class ScopedHandle {
public:
	HANDLE value = nullptr;
	ScopedHandle() = default;
	ScopedHandle(const ScopedHandle &) = delete;
	ScopedHandle &operator=(const ScopedHandle &) = delete;
	~ScopedHandle() { reset(); }

	void reset()
	{
		if (value && value != INVALID_HANDLE_VALUE)
			CloseHandle(value);
		value = nullptr;
	}
};

/* Only the two handles used by this child are inherited. Do not launch with
 * a fallback handle list if setting up the allowlist fails. */
static HANDLE launch_node(const std::wstring &exe, std::wstring args, HANDLE input, HANDLE output)
{
	std::wstring cmd = L"\"" + exe + L"\" " + args;
	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = input;
	si.StartupInfo.hStdOutput = output;
	si.StartupInfo.hStdError = output;

	SIZE_T size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
	if (!size)
		return nullptr;
	std::vector<uint8_t> attributes(size);
	si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)attributes.data();
	if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size))
		return nullptr;
	HANDLE inherited[] = {input, output};
	PROCESS_INFORMATION pi{};
	const bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
						  inherited, sizeof(inherited), nullptr, nullptr) &&
			CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
				       EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
				       &si.StartupInfo, &pi);
	DeleteProcThreadAttributeList(si.lpAttributeList);
	if (!ok)
		return nullptr;
	CloseHandle(pi.hThread);
	return pi.hProcess;
}

/* Only the version probe has an output pipe. The normal result is one short
 * line. A non-responsive probe or excessive output must not keep OBS waiting. */
static std::string ask_node_version(const std::wstring &exe)
{
	SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
	ScopedHandle reader, writer, null_in, process;
	if (!CreatePipe(&reader.value, &writer.value, &inherit, 0) ||
	    !SetHandleInformation(reader.value, HANDLE_FLAG_INHERIT, 0))
		return {};
	null_in.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
				    OPEN_EXISTING, 0, nullptr);
	if (null_in.value == INVALID_HANDLE_VALUE)
		return {};
	process.value = launch_node(exe, L"--version", null_in.value, writer.value);
	if (!process.value)
		return {};
	writer.reset();
	if (WaitForSingleObject(process.value, 3000) != WAIT_OBJECT_0) {
		TerminateProcess(process.value, 0);
		return {};
	}

	char tmp[256];
	DWORD available = 0, got = 0;
	if (!PeekNamedPipe(reader.value, nullptr, 0, nullptr, &available, nullptr) || !available ||
	    available > sizeof(tmp) || !ReadFile(reader.value, tmp, available, &got, nullptr))
		return {};
	std::string text(tmp, got);
	const size_t end = text.find_first_of("\r\n");
	const std::string version = text.substr(0, end);
	if (version.size() < 2 || version[0] != 'v' || version[1] < '0' || version[1] > '9' ||
	    version.find_first_not_of("0123456789.-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", 1) !=
		    std::string::npos)
		return {};
	return version;
}

static int major_of(const std::string &version)
{
	return version.empty() ? 0 : atoi(version.c_str() + 1);
}

static NodeInfo probe_node()
{
	NodeInfo info;
	std::wstring exe = find_node();
	if (exe.empty()) {
		info.problem = "没有找到 Node.js";
		info.hint = "安装 Node.js " + std::to_string(NODE_MIN_MAJOR) +
			    " 或更新版本（nodejs.org，一路下一步），装完重新启动 OBS";
		return info;
	}
	info.exe = to_utf8(exe);
	info.version = ask_node_version(exe);
	if (info.version.empty())
		return info; /* it is there but would not say how old: let the bridge try */
	if (major_of(info.version) < NODE_MIN_MAJOR) {
		info.too_old = true;
		info.problem = "Node.js 版本太旧（" + info.version + "）";
		info.hint = "需要 " + std::to_string(NODE_MIN_MAJOR) +
			    " 或更新版本。到 nodejs.org 下载“长期维护版”安装，装完重新启动 OBS";
	}
	return info;
}

static std::mutex node_mtx;
static NodeInfo node_cached;
static uint64_t node_checked_ms = 0;

NodeInfo node_info(bool recheck)
{
	std::lock_guard<std::mutex> lock(node_mtx);
	uint64_t now = steady_ms();
	bool due = node_checked_ms == 0 || (recheck && now - node_checked_ms >= 2000) ||
		   (!node_cached.problem.empty() && now - node_checked_ms >= 15000);
	if (due) {
		node_cached = probe_node();
		node_checked_ms = now;
	}
	return node_cached;
}

/* -------------------------------------------------------------- spawn */

BridgeHandle spawn_bridge(const std::string &script_name, const std::string &config_json)
{
	/* A complete JSON record fits in one pipe buffer even before the child
	 * starts reading. Delimit it with EOF, as both bridges expect. */
	constexpr DWORD max_input = 64 * 1024;
	if (g_data_root.empty() || config_json.empty() || config_json.size() > max_input) {
		blog(LOG_WARNING, "[livestage] %s: missing data path or invalid configuration size",
		     script_name.c_str());
		return nullptr;
	}
	NodeInfo node = node_info(false);
	if (!node.usable()) {
		blog(LOG_WARNING, "[livestage] spawn %s: %s", script_name.c_str(), node.problem.c_str());
		return nullptr;
	}

	SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
	ScopedHandle reader, writer, null_out;
	if (!CreatePipe(&reader.value, &writer.value, &inherit, max_input) ||
	    !SetHandleInformation(writer.value, HANDLE_FLAG_INHERIT, 0)) {
		blog(LOG_WARNING, "[livestage] %s: stdin unavailable", script_name.c_str());
		return nullptr;
	}

	/* A raw script error may include a URL, secret or transcript. Status is
	 * delivered separately by /bridge, never from captured stdout/stderr. */
	null_out.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
				     OPEN_EXISTING, 0, nullptr);
	if (null_out.value == INVALID_HANDLE_VALUE)
		return nullptr;

	const std::wstring script = L"\"" + to_wide(g_data_root) + L"\\bridge\\" + to_wide(script_name) + L"\"";
	HANDLE process = launch_node(to_wide(node.exe), script, reader.value, null_out.value);
	if (!process) {
		blog(LOG_WARNING, "[livestage] spawn %s failed", script_name.c_str());
		return nullptr;
	}

	reader.reset(); /* only the child reads; its exit now breaks the pipe */
	DWORD written = 0;
	const bool fed = WriteFile(writer.value, config_json.data(), (DWORD)config_json.size(), &written, nullptr) &&
			 written == config_json.size();
	writer.reset();
	if (!fed) {
		kill_bridge(process);
		blog(LOG_WARNING, "[livestage] %s: could not hand over configuration", script_name.c_str());
		return nullptr;
	}

	blog(LOG_INFO, "[livestage] spawned %s (pid=%lu)", script_name.c_str(), GetProcessId(process));
	return process;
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
