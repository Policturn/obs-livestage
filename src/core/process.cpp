/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "process.hpp"

#include <obs.h>

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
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
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
	std::wstring wide(len > 1 ? (size_t)(len - 1) : 0, L'\0');
	if (len > 1)
		MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), len);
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

/* Runs "<exe> --version" and returns what it printed ("v24.12.0"), or empty when
 * it did not answer within three seconds. No thread of ours is left behind:
 * the pipe is polled, and a node that hangs is terminated. */
static std::string ask_node_version(const std::wstring &exe)
{
	SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
	HANDLE out_read = nullptr, out_write = nullptr;
	if (!CreatePipe(&out_read, &out_write, &inherit, 0))
		return {};
	SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0); /* ours only */
	HANDLE null_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
				     &inherit, OPEN_EXISTING, 0, nullptr);
	if (null_in == INVALID_HANDLE_VALUE)
		null_in = nullptr;

	std::wstring cmd = L"\"" + exe + L"\" --version";
	std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
	mutable_cmd.push_back(0);

	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = null_in; /* nothing to read: node just prints and leaves */
	si.StartupInfo.hStdOutput = out_write;
	si.StartupInfo.hStdError = out_write;
	std::vector<HANDLE> inherited;
	inherited.push_back(out_write);
	if (null_in)
		inherited.push_back(null_in);
	std::vector<uint8_t> attr_buf;
	SIZE_T attr_size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
	attr_buf.resize(attr_size);
	auto attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf.data();
	InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
	UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
				  inherited.data(), inherited.size() * sizeof(HANDLE), nullptr, nullptr);

	PROCESS_INFORMATION pi{};
	BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
				 EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
				 nullptr, &si.StartupInfo, &pi);
	DeleteProcThreadAttributeList(attrs);
	if (null_in)
		CloseHandle(null_in);
	CloseHandle(out_write); /* ours; once the child is gone its copy closes too */
	if (!ok) {
		CloseHandle(out_read);
		return {};
	}
	CloseHandle(pi.hThread);

	std::string text;
	char tmp[512];
	uint64_t deadline = steady_ms() + 3000;
	for (;;) {
		DWORD avail = 0;
		if (PeekNamedPipe(out_read, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
			DWORD got = 0;
			if (ReadFile(out_read, tmp, (DWORD)(avail > sizeof(tmp) ? sizeof(tmp) : avail), &got, nullptr) && got)
				text.append(tmp, got);
			continue;
		}
		bool exited = WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0;
		if (exited) {
			/* whatever it wrote just before leaving */
			if (PeekNamedPipe(out_read, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
				DWORD got = 0;
				if (ReadFile(out_read, tmp, (DWORD)(avail > sizeof(tmp) ? sizeof(tmp) : avail), &got, nullptr) && got)
					text.append(tmp, got);
			}
			break;
		}
		if (steady_ms() > deadline) {
			TerminateProcess(pi.hProcess, 0);
			break;
		}
		Sleep(15);
	}
	CloseHandle(pi.hProcess);
	CloseHandle(out_read);

	size_t start = 0;
	while (start < text.size() && text[start] != 'v')
		start++;
	size_t end = start;
	while (end < text.size() && text[end] != '\r' && text[end] != '\n')
		end++;
	std::string version = text.substr(start, end - start);
	while (!version.empty() && (version.back() == ' ' || version.back() == '\t'))
		version.pop_back();
	return version.size() >= 2 && version[1] >= '0' && version[1] <= '9' ? version : std::string();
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

/* ------------------------------------------------------- bridge output */

/* What a bridge printed, newest last. A bridge that dies on start-up says why
 * on stderr, and this is the only place anyone can read it. */
struct OutputBuf {
	std::mutex mtx;
	std::vector<std::string> lines;
	size_t dropped = 0;
};
static std::mutex out_mtx;
static std::map<std::string, std::shared_ptr<OutputBuf>> out_last;
static std::mutex readers_mtx;
static std::condition_variable readers_done;
static size_t readers_live = 0;

static void push_line(const std::shared_ptr<OutputBuf> &buf, const std::string &script,
		      std::string line)
{
	while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
		line.pop_back();
	if (line.empty())
		return;
	{
		std::lock_guard<std::mutex> lock(buf->mtx);
		buf->lines.push_back(line);
		if (buf->lines.size() > 60) {
			buf->lines.erase(buf->lines.begin());
			buf->dropped++;
		}
	}
	/* debug level: there when someone sends their log, quiet otherwise */
	blog(LOG_DEBUG, "[livestage] %s: %s", script.c_str(), line.c_str());
}

static void drain_output(HANDLE read_end, std::string script, std::shared_ptr<OutputBuf> buf)
{
	char tmp[4096];
	std::string pending;
	for (;;) {
		DWORD n = 0;
		if (!ReadFile(read_end, tmp, sizeof(tmp), &n, nullptr) || n == 0)
			break; /* EOF: the script is gone */
		pending.append(tmp, n);
		size_t nl;
		while ((nl = pending.find('\n')) != std::string::npos) {
			push_line(buf, script, pending.substr(0, nl));
			pending.erase(0, nl + 1);
		}
		if (pending.size() > 8192) { /* no newline for a long time: do not grow */
			push_line(buf, script, pending);
			pending.clear();
		}
	}
	if (!pending.empty())
		push_line(buf, script, pending);
	CloseHandle(read_end);
	std::lock_guard<std::mutex> lock(readers_mtx);
	readers_live--;
	readers_done.notify_all();
}

std::vector<std::string> bridge_output(const std::string &script_name, size_t max_lines)
{
	std::shared_ptr<OutputBuf> buf;
	{
		std::lock_guard<std::mutex> lock(out_mtx);
		auto it = out_last.find(script_name);
		if (it != out_last.end())
			buf = it->second;
	}
	std::vector<std::string> out;
	if (!buf)
		return out;
	std::lock_guard<std::mutex> lock(buf->mtx);
	size_t from = buf->lines.size() > max_lines ? buf->lines.size() - max_lines : 0;
	for (size_t i = from; i < buf->lines.size(); i++)
		out.push_back(buf->lines[i]);
	return out;
}

void process_shutdown()
{
	std::unique_lock<std::mutex> lock(readers_mtx);
	if (!readers_done.wait_for(lock, std::chrono::seconds(3), [] { return readers_live == 0; }))
		blog(LOG_WARNING, "[livestage] %zu bridge output reader(s) still running at shutdown",
		     readers_live);
}

/* -------------------------------------------------------------- spawn */

BridgeHandle spawn_bridge(const std::string &script_name, const std::string &config_json)
{
	if (g_data_root.empty())
		return nullptr;

	NodeInfo node = node_info(false);
	if (!node.usable()) {
		blog(LOG_WARNING, "[livestage] spawn %s: %s", script_name.c_str(),
		     node.problem.c_str());
		return nullptr;
	}

	std::wstring cmd = L"\"" + to_wide(node.exe) + L"\" \"" + to_wide(g_data_root) +
			   L"\\bridge\\" + to_wide(script_name) + L"\"";
	std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
	mutable_cmd.push_back(0);

	/* The bridge's configuration -- token, link, API key -- goes in through a
	 * pipe. The command line is listed by every process tool on the machine,
	 * so nothing secret belongs on it. */
	std::string input = config_json + "\n";
	SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
	HANDLE read_end = nullptr, write_end = nullptr;
	HANDLE out_read = nullptr, out_write = nullptr;
	if (!CreatePipe(&read_end, &write_end, &inherit, 0) ||
	    !CreatePipe(&out_read, &out_write, &inherit, 0)) {
		blog(LOG_WARNING, "[livestage] spawn %s: pipe failed err=%lu",
		     script_name.c_str(), GetLastError());
		return nullptr;
	}
	SetHandleInformation(write_end, HANDLE_FLAG_INHERIT, 0); /* for us only */
	SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
	DWORD written = 0;
	bool fed = WriteFile(write_end, input.data(), (DWORD)input.size(), &written, nullptr) &&
		   written == input.size();
	CloseHandle(write_end); /* the child reads its config and then EOF */
	if (!fed) {
		blog(LOG_WARNING, "[livestage] spawn %s: could not hand over the config",
		     script_name.c_str());
		CloseHandle(read_end);
		CloseHandle(out_read);
		CloseHandle(out_write);
		return nullptr;
	}

	auto buf = std::make_shared<OutputBuf>();
	{
		std::lock_guard<std::mutex> lock(out_mtx);
		out_last[script_name] = buf;
	}

	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = read_end;
	si.StartupInfo.hStdOutput = out_write;
	si.StartupInfo.hStdError = out_write;
	/* Only these two handles may be inherited: no other handle of this process
	 * leaks into the bridge. */
	HANDLE inherited[] = {read_end, out_write};
	std::vector<uint8_t> attr_buf;
	SIZE_T attr_size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
	attr_buf.resize(attr_size);
	auto attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf.data();
	InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
	UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
				  inherited, sizeof(inherited), nullptr, nullptr);

	PROCESS_INFORMATION pi{};
	BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
				 EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
				 nullptr, &si.StartupInfo, &pi);
	DWORD err = ok ? 0 : GetLastError();
	DeleteProcThreadAttributeList(attrs);
	CloseHandle(read_end); /* ours; the child holds its own copy now */
	CloseHandle(out_write); /* ours; EOF on out_read once the child is gone */
	if (!ok) {
		CloseHandle(out_read);
		blog(LOG_WARNING, "[livestage] spawn %s failed err=%lu", script_name.c_str(), err);
		return nullptr;
	}
	CloseHandle(pi.hThread);

	{
		std::lock_guard<std::mutex> lock(readers_mtx);
		readers_live++;
	}
	try {
		std::thread(drain_output, out_read, script_name, buf).detach();
	} catch (const std::exception &e) {
		/* no thread to read the output: the bridge cannot be left running
		 * against a pipe nobody drains (it would block on its first line) */
		std::lock_guard<std::mutex> lock(readers_mtx);
		readers_live--;
		CloseHandle(out_read);
		TerminateProcess(pi.hProcess, 0);
		WaitForSingleObject(pi.hProcess, 3000);
		CloseHandle(pi.hProcess);
		blog(LOG_WARNING, "[livestage] spawn %s: no reader thread (%s)",
		     script_name.c_str(), e.what());
		return nullptr;
	}

	/* the caller owns hProcess: that is what makes alive/kill exact */
	blog(LOG_INFO, "[livestage] spawned %s (pid=%lu)", script_name.c_str(), pi.dwProcessId);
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
