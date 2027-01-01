/* Livestage - GPL-2.0. Internal provider registry. */
#pragma once
#include <map>
#include <string>
#include <vector>
namespace livestage {
struct DiagLine;
void providers_start();
void providers_stop();
void providers_diag(std::vector<DiagLine> &lines);
size_t source_count();
std::map<std::string, size_t> template_usage();
std::map<std::string, std::string> legacy_templates();
void publish_danmaku(const std::string &session, const std::string &payload);
} // namespace livestage
