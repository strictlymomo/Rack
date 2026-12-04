#include "Resolve.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>


using namespace rack;

namespace studio_engineer {

bool equalFold(const std::string& a, const std::string& b) {
	return string::lowercase(a) == string::lowercase(b);
}


json_t* jsonPick(json_t* object, const char* a, const char* b, const char* c) {
	if (!json_is_object(object))
		return NULL;
	json_t* value = json_object_get(object, a);
	if (value)
		return value;
	if (b) {
		value = json_object_get(object, b);
		if (value)
			return value;
	}
	if (c)
		return json_object_get(object, c);
	return NULL;
}


ModuleRef parseModuleRef(json_t* value) {
	ModuleRef ref;
	if (!value)
		return ref;
	if (json_is_string(value)) {
		std::string text = string::trim(json_string_value(value));
		ref.raw = text;
		if (text.empty())
			return ref;
		std::string lower = string::lowercase(text);
		if (lower == "new") {
			ref.valid = true;
			ref.isNew = true;
			ref.id = 0;
			return ref;
		}
		if (lower.size() > 3 && lower.compare(0, 3, "new") == 0) {
			char* end = NULL;
			long index = std::strtol(lower.c_str() + 3, &end, 10);
			if (end && end != lower.c_str() + 3 && *end == '\0' && index >= 1) {
				ref.valid = true;
				ref.isNew = true;
				ref.id = (int64_t) index;
				return ref;
			}
		}
		char* end = NULL;
		long long number = std::strtoll(text.c_str(), &end, 10);
		if (end && end != text.c_str() && *end == '\0') {
			ref.valid = true;
			ref.id = (int64_t) number;
			return ref;
		}
		ref.valid = true;
		ref.alias = lower;
		return ref;
	}
	if (json_is_integer(value)) {
		ref.valid = true;
		ref.id = (int64_t) json_integer_value(value);
		ref.raw = string::f("%lld", (long long) ref.id);
		return ref;
	}
	if (json_is_real(value)) {
		ref.valid = true;
		ref.id = (int64_t) std::llround(json_real_value(value));
		ref.raw = string::f("%lld", (long long) ref.id);
		return ref;
	}
	return ref;
}


std::string extractJsonObject(const std::string& text) {
	std::string source = text;
	size_t fence = source.find("```");
	if (fence != std::string::npos) {
		size_t start = source.find('\n', fence);
		size_t end = source.rfind("```");
		if (start != std::string::npos && end != std::string::npos && end > start)
			source = source.substr(start + 1, end - start - 1);
	}
	size_t begin = source.find('{');
	size_t end = source.rfind('}');
	if (begin == std::string::npos || end == std::string::npos || end < begin)
		return "";
	return source.substr(begin, end - begin + 1);
}


std::string compactKey(std::string text) {
	std::string out;
	for (unsigned char c : string::lowercase(text)) {
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			out.push_back((char) c);
	}
	return out;
}


static bool droppedPortWord(const std::string& token) {
	return token == "input" || token == "output" || token == "port" || token == "ports"
		|| token == "cv" || token == "in" || token == "out" || token == "jack" || token == "jacks";
}


static std::string normalizePortToken(std::string token) {
	token = string::lowercase(token);
	if (token == "1v" || token == "1voct" || token == "voct" || token == "pitch" || token == "vpo")
		return "pitch";
	if (token == "trig" || token == "trigger")
		return "gate";
	if (token == "fm" || token == "freq")
		return "frequency";
	if (token == "pw")
		return "pulsewidth";
	return token;
}


static std::vector<std::string> portTokens(std::string text) {
	text = string::lowercase(text);
	std::string token;
	std::vector<std::string> tokens;
	auto flush = [&]() {
		if (token.empty())
			return;
		token = normalizePortToken(token);
		if (!droppedPortWord(token))
			tokens.push_back(token);
		token.clear();
	};
	for (unsigned char c : text) {
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			token.push_back((char) c);
		else
			flush();
	}
	flush();
	return tokens;
}


std::string portKey(std::string text) {
	std::vector<std::string> tokens = portTokens(text);
	std::string out;
	for (size_t i = 0; i < tokens.size(); i++) {
		if (i)
			out.push_back(' ');
		out += tokens[i];
	}
	return out;
}


int editDistance(const std::string& a, const std::string& b) {
	size_t n = a.size();
	size_t m = b.size();
	if (n > 40 || m > 40)
		return 99;
	std::vector<int> prev(m + 1), cur(m + 1);
	for (size_t j = 0; j <= m; j++)
		prev[j] = (int) j;
	for (size_t i = 1; i <= n; i++) {
		cur[0] = (int) i;
		for (size_t j = 1; j <= m; j++) {
			int cost = a[i - 1] == b[j - 1] ? 0 : 1;
			cur[j] = std::min(std::min(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
		}
		prev.swap(cur);
	}
	return prev[m];
}


int portScore(const std::string& wantKey, const std::string& haveKey) {
	if (wantKey.empty() || haveKey.empty())
		return 0;
	if (wantKey == haveKey)
		return 100;
	const std::string& shortK = wantKey.size() <= haveKey.size() ? wantKey : haveKey;
	const std::string& longK = wantKey.size() <= haveKey.size() ? haveKey : wantKey;
	if (shortK.size() >= 3 && longK.find(shortK) != std::string::npos)
		return 80 + (int) std::min(shortK.size(), (size_t) 15);
	std::string a = wantKey;
	std::string b = haveKey;
	a.erase(std::remove(a.begin(), a.end(), ' '), a.end());
	b.erase(std::remove(b.begin(), b.end(), ' '), b.end());
	int dist = editDistance(a, b);
	int minLen = (int) std::min(a.size(), b.size());
	if (dist == 1 && minLen >= 3)
		return 70;
	if (dist == 2 && minLen >= 5)
		return 62;
	return 0;
}


bool parseIdToken(const std::string& label, int* id) {
	std::string s = string::lowercase(string::trim(label));
	if (s.size() > 3 && (s.compare(0, 3, "id ") == 0 || s.compare(0, 3, "id:") == 0))
		s = string::trim(s.substr(3));
	else if (!s.empty() && s[0] == '#')
		s = string::trim(s.substr(1));
	else if (s.size() > 5 && s.compare(0, 5, "port ") == 0)
		s = string::trim(s.substr(5));
	if (s.empty())
		return false;
	for (unsigned char c : s) {
		if (c < '0' || c > '9')
			return false;
	}
	*id = (int) std::strtol(s.c_str(), NULL, 10);
	return true;
}


std::string jsonTextValue(json_t* value) {
	if (json_is_string(value))
		return string::trim(json_string_value(value));
	if (json_is_integer(value))
		return string::f("%lld", (long long) json_integer_value(value));
	if (json_is_real(value))
		return string::f("%d", (int) std::llround(json_real_value(value)));
	if (!json_is_object(value))
		return "";
	json_t* name = jsonPick(value, "name", "label", "port");
	if (json_is_string(name) && string::trim(json_string_value(name)).size())
		return string::trim(json_string_value(name));
	json_t* id = json_object_get(value, "id");
	if (!id)
		id = json_object_get(value, "portId");
	if (json_is_integer(id))
		return string::f("%lld", (long long) json_integer_value(id));
	if (json_is_string(id))
		return string::trim(json_string_value(id));
	return "";
}


bool parseLeadingNumber(const std::string& text, float* number) {
	std::string s = string::trim(text);
	if (s.empty())
		return false;
	char* end = NULL;
	float value = std::strtof(s.c_str(), &end);
	if (!end || end == s.c_str())
		return false;
	*number = value;
	return true;
}


// Port match: exact display name, then port id, then one near name.
// A near name drops input, output, port, cv, in, out, and jack.
// A unique prefix or a small edit distance can apply.
// Two equal names do not apply.
static std::vector<std::string> candidatePortKeys(const std::string& label) {
	std::vector<std::string> tokens = portTokens(label);
	std::vector<std::string> keys;
	// "LFO 6 Sine" can still match "Sine" by trying suffixes of the normalized token list.
	for (size_t start = 0; start < tokens.size(); start++) {
		std::string key;
		for (size_t i = start; i < tokens.size(); i++) {
			if (!key.empty())
				key.push_back(' ');
			key += tokens[i];
		}
		if (!key.empty() && std::find(keys.begin(), keys.end(), key) == keys.end())
			keys.push_back(key);
	}
	return keys;
}


int findPortId(engine::Module* module, bool input, const std::string& label) {
	if (!module)
		return -1;
	std::string want = string::trim(label);
	if (want.empty())
		return -1;
	const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
	for (int i = 0; i < (int) infos.size(); i++) {
		if (!infos[i])
			continue;
		if (equalFold(infos[i]->getName(), want) || equalFold(infos[i]->name, want) || equalFold(infos[i]->getFullName(), want))
			return i;
	}
	int id = -1;
	if (parseIdToken(want, &id) && id >= 0 && id < (int) infos.size() && infos[id])
		return id;
	// If a module exposes only one live port on this side, accept it as the intended target.
	if ((int) infos.size() == 1 && infos[0])
		return 0;
	std::vector<std::string> wantKeys = candidatePortKeys(want);
	int best = -1;
	int bestScore = 0;
	int second = 0;
	for (int i = 0; i < (int) infos.size(); i++) {
		if (!infos[i])
			continue;
		std::string haveName = portKey(infos[i]->getName());
		std::string haveShort = portKey(infos[i]->name);
		std::string haveFull = portKey(infos[i]->getFullName());
		int score = 0;
		for (const std::string& wantKey : wantKeys) {
			score = std::max(score, portScore(wantKey, haveName));
			score = std::max(score, portScore(wantKey, haveShort));
			score = std::max(score, portScore(wantKey, haveFull));
		}
		if (score > bestScore) {
			second = bestScore;
			bestScore = score;
			best = i;
		}
		else if (score > second) {
			second = score;
		}
	}
	if (bestScore >= 60 && bestScore - second >= 8)
		return best;
	return -1;
}


int findParamId(engine::Module* module, const std::string& label) {
	if (!module)
		return -1;
	std::string want = string::trim(label);
	if (want.empty())
		return -1;
	int exact = -1;
	int exactCount = 0;
	std::string wantKey = compactKey(want);
	int key = -1;
	int keyCount = 0;
	for (int i = 0; i < (int) module->paramQuantities.size(); i++) {
		engine::ParamQuantity* pq = module->paramQuantities[i];
		if (!pq)
			continue;
		if (equalFold(pq->getLabel(), want) || equalFold(pq->name, want)) {
			exact = i;
			exactCount++;
		}
		std::string nameKey = compactKey(pq->getLabel());
		if (!wantKey.empty() && !nameKey.empty() && nameKey == wantKey) {
			key = i;
			keyCount++;
		}
	}
	if (exactCount == 1)
		return exact;
	if (exactCount > 1)
		return -2;
	int id = -1;
	if (parseIdToken(want, &id) && id >= 0 && id < (int) module->paramQuantities.size() && module->paramQuantities[id])
		return id;
	if (keyCount == 1)
		return key;
	if (keyCount > 1)
		return -2;
	return -1;
}


bool pluginMatches(plugin::Plugin* plugin, const std::string& slug, const std::string& key) {
	if (!plugin)
		return false;
	if (equalFold(plugin->slug, slug) || equalFold(plugin->name, slug) || equalFold(plugin->brand, slug))
		return true;
	if (key.empty())
		return false;
	return compactKey(plugin->slug) == key || compactKey(plugin->name) == key || compactKey(plugin->brand) == key;
}


plugin::Plugin* findPlugin(const std::string& slug) {
	std::string want = string::trim(slug);
	if (want.empty())
		return NULL;
	plugin::Plugin* exact = plugin::getPlugin(want);
	if (exact)
		return exact;
	std::string key = compactKey(want);
	plugin::Plugin* found = NULL;
	for (plugin::Plugin* plugin : plugin::plugins) {
		if (!pluginMatches(plugin, want, key))
			continue;
		if (found)
			return NULL;
		found = plugin;
	}
	return found;
}


void collectPlugins(std::vector<plugin::Plugin*>& plugins) {
	plugin::Plugin* fundamental = plugin::getPlugin("Fundamental");
	plugin::Plugin* core = plugin::getPlugin("Core");
	if (fundamental)
		plugins.push_back(fundamental);
	if (core)
		plugins.push_back(core);
	for (plugin::Plugin* plugin : plugin::plugins) {
		if (!plugin || plugin == fundamental || plugin == core)
			continue;
		plugins.push_back(plugin);
	}
}


static bool modelMatchesExact(plugin::Model* model, const std::string& want) {
	return model && (equalFold(model->slug, want) || equalFold(model->name, want));
}


static plugin::Model* findModelIn(const std::vector<plugin::Plugin*>& plugins, const std::string& want) {
	for (plugin::Plugin* plugin : plugins) {
		if (!plugin)
			continue;
		for (plugin::Model* model : plugin->models) {
			if (modelMatchesExact(model, want))
				return model;
		}
	}
	std::string key = compactKey(want);
	if (key.size() < 3)
		return NULL;
	plugin::Model* near = NULL;
	int hits = 0;
	for (plugin::Plugin* plugin : plugins) {
		if (!plugin)
			continue;
		for (plugin::Model* model : plugin->models) {
			if (!model || model->hidden)
				continue;
			std::string nameKey = compactKey(model->name);
			std::string slugKey = compactKey(model->slug);
			bool match = nameKey == key || slugKey == key;
			if (!match && key.size() >= 4)
				match = (!nameKey.empty() && nameKey.find(key) != std::string::npos) || (!slugKey.empty() && slugKey.find(key) != std::string::npos);
			if (!match)
				continue;
			near = model;
			hits++;
		}
	}
	if (hits == 1)
		return near;
	return NULL;
}


plugin::Model* findInstalledModel(const std::string& pluginSlug, const std::string& modelSlug) {
	std::string wantModel = string::trim(modelSlug);
	if (wantModel.empty())
		return NULL;
	std::vector<plugin::Plugin*> all;
	collectPlugins(all);
	if (!string::trim(pluginSlug).empty()) {
		plugin::Plugin* plugin = findPlugin(pluginSlug);
		if (plugin) {
			std::vector<plugin::Plugin*> named;
			named.push_back(plugin);
			plugin::Model* model = findModelIn(named, wantModel);
			if (model)
				return model;
		}
	}
	return findModelIn(all, wantModel);
}

} // namespace studio_engineer
