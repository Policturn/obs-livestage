/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Chain self-check, see the header.
 */
#include "diagnostics.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>

namespace livestage {

struct ProviderSlot {
	ProviderSlot(const void *token, DiagProvider fn, int order)
		: owner(token), provider(std::move(fn)), group(order)
	{
	}

	const void *owner;
	const DiagProvider provider;
	const int group;
	std::recursive_mutex gate;
	bool active = true;
};

static std::mutex diag_mtx;
static std::vector<std::shared_ptr<ProviderSlot>> diag_providers;

/* A collector may already have a snapshot. Revoke that slot and drain its
 * current call before the owner is destroyed. Never wait under diag_mtx. */
static void replace_provider(const void *owner, std::shared_ptr<ProviderSlot> replacement)
{
	std::shared_ptr<ProviderSlot> old;
	{
		std::lock_guard<std::mutex> lock(diag_mtx);
		for (auto it = diag_providers.begin(); it != diag_providers.end(); ++it) {
			if ((*it)->owner == owner) {
				old = std::move(*it);
				diag_providers.erase(it);
				break;
			}
		}
		if (replacement) {
			auto pos = std::upper_bound(diag_providers.begin(), diag_providers.end(), replacement->group,
						    [](int group, const auto &entry) { return group < entry->group; });
			diag_providers.insert(pos, std::move(replacement));
		}
	}
	if (old) {
		std::lock_guard<std::recursive_mutex> lock(old->gate);
		old->active = false;
	}
}

void diag_add_provider(const void *owner, DiagProvider fn, int group)
{
	replace_provider(owner, std::make_shared<ProviderSlot>(owner, std::move(fn), group));
}

void diag_remove_provider(const void *owner)
{
	replace_provider(owner, nullptr);
}

std::vector<DiagLine> diag_collect()
{
	std::vector<std::shared_ptr<ProviderSlot>> ordered;
	{
		std::lock_guard<std::mutex> lock(diag_mtx);
		ordered = diag_providers;
	}

	std::vector<DiagLine> lines;
	for (const auto &slot : ordered) {
		std::lock_guard<std::recursive_mutex> lock(slot->gate);
		if (!slot->active || !slot->provider)
			continue;
		try {
			slot->provider(lines);
		} catch (...) {
			lines.push_back({"自检", DiagState::Fail, "此项状态暂不可用", "请稍后重新检查"});
		}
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
		return "到弹幕姬网页重新生成链接，在 Livestage 面板的“高级设置”里更新对应的直播间";
	if (error.find("连不上弹幕姬服务器") != std::string::npos)
		return "检查这台电脑的网络或代理能不能打开 blc.huixinghao.cn";
	if (error.find("bilibili ws auth failed") != std::string::npos)
		return "弹幕姬给的凭据被 B 站拒绝了。重新生成一条链接";
	if (error.find("不是 DeepSeek") != std::string::npos ||
	    error.find("API Key 无效") != std::string::npos)
		return "到 platform.deepseek.com 创建 DeepSeek 的 API Key，在 Livestage 面板的“高级设置”里更新";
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
