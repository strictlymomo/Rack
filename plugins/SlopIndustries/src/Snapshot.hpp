#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <rack.hpp>


namespace studio_engineer {

std::string moduleTitle(rack::engine::Module* module);
std::map<std::string, int> buildTitleCounts();
std::string moduleLabel(rack::engine::Module* module, const std::map<std::string, int>& titleCounts);
std::string moduleLabel(rack::engine::Module* module);
std::string portName(rack::engine::Module* module, bool input, int portId);
std::string voltageText(rack::engine::Port& port);
std::string mermaidText(std::string text);
std::string quoteName(std::string name);
float paramDisplayFor(rack::engine::ParamQuantity* pq, float v);
std::string paramRangeText(rack::engine::ParamQuantity* pq);

std::string contextSentence(const std::vector<int64_t>& ids);
std::string signalMermaid(const std::vector<int64_t>& contextIds, const std::vector<int64_t>& extraIds);
std::string describeSnapshot(const std::vector<int64_t>& contextIds);
std::vector<std::string> inspectedNames(const std::vector<int64_t>& ids);

const char* variationFocus(int variation);
bool promptNeedsResearch(const std::string& request);
bool promptWantsModules(const std::string& request);
std::string activeNotesRolePrompt();
std::string permuteSystemPrompt(bool wantsModules, bool wantsResearch, bool hasUserRequest);
std::string askSystemPrompt(bool hasUserRequest);

} // namespace studio_engineer
