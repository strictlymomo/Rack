#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <rack.hpp>


namespace studio_engineer {

struct ModuleRef {
	bool valid = false;
	bool isNew = false;
	int64_t id = -1;
	std::string alias;
	std::string raw;
};


bool equalFold(const std::string& a, const std::string& b);
json_t* jsonPick(json_t* object, const char* a, const char* b = NULL, const char* c = NULL);
ModuleRef parseModuleRef(json_t* value);
std::string extractJsonObject(const std::string& text);
std::string compactKey(std::string text);
std::string portKey(std::string text);
int editDistance(const std::string& a, const std::string& b);
int portScore(const std::string& wantKey, const std::string& haveKey);
bool parseIdToken(const std::string& label, int* id);
std::string jsonTextValue(json_t* value);
bool parseLeadingNumber(const std::string& text, float* number);
int findPortId(rack::engine::Module* module, bool input, const std::string& label);
int findParamId(rack::engine::Module* module, const std::string& label);
bool pluginMatches(rack::plugin::Plugin* plugin, const std::string& slug, const std::string& key);
rack::plugin::Plugin* findPlugin(const std::string& slug);
void collectPlugins(std::vector<rack::plugin::Plugin*>& plugins);
rack::plugin::Model* findInstalledModel(const std::string& pluginSlug, const std::string& modelSlug);

} // namespace studio_engineer
