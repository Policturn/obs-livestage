/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Chain self-check, see the header.
 */
#include "diagnostics.hpp"

#include <algorithm>
#include <map>
#include <mutex>
#include <utility>

namespace livestage {

static std::mutex diag_mtx;
static std::vector<std::pair<const void *, DiagProvider>> diag_providers; /* registration order */
static std::map<const void *, int> diag_groups;

/* caller holds diag_mtx */
static void erase_locked(const void *owner)
{
	for (auto it = diag_providers.begin(); it != diag_providers.end(); ++it) {
		if (it->first == owner) {
			diag_providers.erase(it);
			break;
		}
	}
	diag_groups.erase(owner);
}

void diag_add_provider(const void *owner, DiagProvider fn, int group)
{
	std::lock_guard<std::mutex> lock(diag_mtx);
	erase_locked(owner);
	diag_providers.emplace_back(owner, std::move(fn));
	diag_groups[owner] = group;
}

void diag_remove_provider(const void *owner)
{
	std::lock_guard<std::mutex> lock(diag_mtx);
	erase_locked(owner);
}

std::vector<DiagLine> diag_collect()
{
	/* The providers are copied out and run without the lock held: they take
	 * their own locks, and one that blocks must not block registration. */
	std::vector<std::pair<int, DiagProvider>> ordered;
	{
		std::lock_guard<std::mutex> lock(diag_mtx);
		ordered.reserve(diag_providers.size());
		for (auto &[owner, fn] : diag_providers) {
			auto g = diag_groups.find(owner);
			ordered.emplace_back(g == diag_groups.end() ? 1 : g->second, fn);
		}
	}
	std::stable_sort(ordered.begin(), ordered.end(),
			 [](const auto &a, const auto &b) { return a.first < b.first; });

	std::vector<DiagLine> lines;
	for (auto &[group, fn] : ordered) {
		if (fn)
			fn(lines);
	}
	return lines;
}

std::string diag_text(const std::vector<DiagLine> &lines)
{
	std::string out;
	for (const DiagLine &line : lines) {
		out.append(line.depth > 0 ? "    " : "  ");
		out.append(line.name).append("：").append(line.detail);
		switch (line.state) {
		case DiagState::Fail:
			out.append("  ← 没通");
			break;
		case DiagState::Warn:
			out.append("  ← 要留意");
			break;
		case DiagState::Ok:
		case DiagState::Info:
			break;
		}
		out.append("\n");
		if (!line.hint.empty())
			out.append(line.depth > 0 ? "        " : "      ")
				.append("怎么办：")
				.append(line.hint)
				.append("\n");
	}
	return out;
}

std::string diag_hint_for_error(const std::string &error)
{
	if (error.find("无效或已过期") != std::string::npos)
		return "链接过期了。到弹幕姬网页重新生成一条，粘到来源属性的“星幻弹幕链接”里";
	if (error.find("连不上弹幕姬服务器") != std::string::npos)
		return "检查这台电脑的网络或代理能不能打开 blc.huixinghao.cn";
	if (error.find("bilibili ws auth failed") != std::string::npos)
		return "弹幕姬给的凭据被 B 站拒绝了。重新生成一条链接";
	if (error.find("不是 DeepSeek") != std::string::npos ||
	    error.find("API Key 无效") != std::string::npos)
		return "到 platform.deepseek.com 创建 DeepSeek 的 API Key（别家的密钥不通用），填进来源属性";
	if (error.find("余额不足") != std::string::npos)
		return "到 DeepSeek 平台给账户充值";
	if (error.find("繁忙") != std::string::npos || error.find("请求太多") != std::string::npos ||
	    error.find("超时") != std::string::npos)
		return "DeepSeek 那边暂时不通，过一会儿会自己再试";
	if (error.find("连不上 DeepSeek") != std::string::npos)
		return "检查这台电脑的网络或代理能不能访问 api.deepseek.com";
	if (error.find("Node.js") != std::string::npos)
		return "按上面 Node.js 那一行说的做";
	return "";
}

} // namespace livestage
