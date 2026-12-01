#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include <rack.hpp>


using namespace rack;


static const float PANEL_W = 36.f * RACK_GRID_WIDTH;
static const int MAX_ACTIONS = 8;
static const size_t MAX_SNAPSHOT_CHARS = 30000;
static const char* DEFAULT_API_URL = "https://api.openai.com/v1/chat/completions";
static const char* DEFAULT_MODEL = "gpt-4o-mini";


// Notes module text: ShareTechMono, 12 px, RGB 255 215 20.
static const float NOTES_FONT_SIZE = 12.f;
static const NVGcolor NOTES_FG = nvgRGB(0xff, 0xd7, 0x14);
static const NVGcolor NOTES_BG = nvgRGB(0x00, 0x00, 0x00);
static const float HEADER_H = 26.f;
static const float PROMPT_H = 26.f;


enum StepState {
	STEP_WAIT = 0,
	STEP_RUN = 1,
	STEP_OK = 2,
	STEP_FAIL = 3
};


struct ChainStep {
	StepState state = STEP_WAIT;
	std::string title;
	std::string detail;
	bool open = false;
};


struct ChatLine {
	bool user = false;
	std::string text;
	bool chain = false;
	bool open = true;
	std::string summary;
	StepState summaryState = STEP_RUN;
	std::vector<ChainStep> steps;
};


struct Job {
	std::mutex mutex;
	bool busy = false;
	bool ready = false;
	bool ok = false;
	bool permute = false;
	std::string text;
};


static bool equalFold(const std::string& a, const std::string& b) {
	return string::lowercase(a) == string::lowercase(b);
}


static std::string redactKey(std::string text) {
	std::string key = string::trim(settings::llmApiKey);
	if (key.size() < 12) {
		const char* rackKey = std::getenv("RACK_LLM_API_KEY");
		if (rackKey && std::strlen(rackKey) >= 12)
			key = rackKey;
	}
	if (key.size() < 12) {
		const char* openAiKey = std::getenv("OPENAI_API_KEY");
		if (openAiKey && std::strlen(openAiKey) >= 12)
			key = openAiKey;
	}
	if (key.size() < 12)
		return text;
	size_t pos = 0;
	while ((pos = text.find(key, pos)) != std::string::npos) {
		text.replace(pos, key.size(), "[redacted]");
		pos += 10;
	}
	return text;
}


static std::string keyFromSettings() {
	std::string key = string::trim(settings::llmApiKey);
	if (!key.empty())
		return key;
	const char* rackKey = std::getenv("RACK_LLM_API_KEY");
	if (rackKey && rackKey[0])
		return rackKey;
	const char* openAiKey = std::getenv("OPENAI_API_KEY");
	if (openAiKey && openAiKey[0])
		return openAiKey;
	return "";
}


static bool allowsEmptyKey(const std::string& url) {
	return url.find("127.0.0.1") != std::string::npos
		|| url.find("localhost") != std::string::npos
		|| url.find("0.0.0.0") != std::string::npos;
}


static bool apiSettingsValid() {
	std::string url = string::trim(settings::llmApiUrl);
	std::string modelName = string::trim(settings::llmModel);
	if (url.empty() || modelName.empty())
		return false;
	if (allowsEmptyKey(url))
		return true;
	return !string::trim(settings::llmApiKey).empty();
}


static std::string moduleTitle(engine::Module* module) {
	if (!module || !module->model)
		return "module";
	return module->model->name.empty() ? module->model->slug : module->model->name;
}


static std::string moduleLabel(engine::Module* module) {
	std::string name = moduleTitle(module);
	if (!module || !APP->engine)
		return name;
	int count = 0;
	std::vector<int64_t> ids = APP->engine->getModuleIds();
	for (int64_t id : ids) {
		engine::Module* other = APP->engine->getModule(id);
		if (other && moduleTitle(other) == name)
			count++;
	}
	if (count > 1)
		return name + " " + string::f("%lld", (long long) module->id);
	return name;
}


static std::string portName(engine::Module* module, bool input, int portId) {
	if (!module)
		return "?";
	const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
	if (portId >= 0 && portId < (int) infos.size() && infos[portId] && !infos[portId]->name.empty())
		return infos[portId]->name;
	return string::f("%d", portId + 1);
}


static std::string voltageText(engine::Port& port) {
	int channels = port.getChannels();
	if (channels <= 0)
		return "no voltage";
	if (channels == 1)
		return string::f("%.3f V", port.getVoltage(0));
	std::string text = string::f("%d channels:", channels);
	int shown = std::min(channels, 4);
	for (int c = 0; c < shown; c++)
		text += string::f(" %.3f V", port.getVoltage(c));
	if (channels > shown)
		text += " ...";
	return text;
}


static std::string mermaidText(std::string text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char) text[i];
		if (c < 32 || c == '"' || c == '`' || c == '[' || c == ']' || c == '|' || c == '{' || c == '}' || c == '(' || c == ')' || c == '#')
			out.push_back(' ');
		else
			out.push_back((char) c);
	}
	return out;
}


static std::string contextSentence(const std::vector<int64_t>& ids) {
	if (ids.empty() || !APP->engine)
		return "Context: the whole patch.";
	std::string line = "Context: ";
	int shown = 0;
	int live = 0;
	for (int64_t id : ids) {
		engine::Module* module = APP->engine->getModule(id);
		if (!module)
			continue;
		live++;
		if (shown >= 3)
			continue;
		if (shown)
			line += ", ";
		line += moduleLabel(module);
		shown++;
	}
	if (!shown)
		return "Context: the whole patch.";
	if (live > shown)
		line += string::f(", and %d more", live - shown);
	line += ".";
	return line;
}


struct CableNote {
	int64_t outputModuleId = -1;
	int outputId = -1;
	int64_t inputModuleId = -1;
	int inputId = -1;
	std::string voltage;
};


static std::string signalMermaid(const std::vector<int64_t>& contextIds, const std::vector<int64_t>& extraIds) {
	if (!APP->engine || !APP->scene || !APP->scene->rack)
		return "";

	std::set<int64_t> context(contextIds.begin(), contextIds.end());
	std::set<int64_t> extra(extraIds.begin(), extraIds.end());
	bool whole = context.empty();
	std::set<int64_t> nodes;
	std::vector<CableNote> cables;

	std::vector<int64_t> cableIds = APP->engine->getCableIds();
	for (int64_t cableId : cableIds) {
		engine::Cable* cable = APP->engine->getCable(cableId);
		if (!cable || !cable->outputModule || !cable->inputModule)
			continue;
		int64_t outputId = cable->outputModule->id;
		int64_t inputId = cable->inputModule->id;
		bool touch = whole || context.count(outputId) || context.count(inputId) || extra.count(outputId) || extra.count(inputId);
		if (!touch)
			continue;
		CableNote note;
		note.outputModuleId = outputId;
		note.outputId = cable->outputId;
		note.inputModuleId = inputId;
		note.inputId = cable->inputId;
		if (note.outputId >= 0 && note.outputId < (int) cable->outputModule->outputs.size())
			note.voltage = voltageText(cable->outputModule->outputs[note.outputId]);
		cables.push_back(note);
		nodes.insert(outputId);
		nodes.insert(inputId);
		if ((int) cables.size() >= 80)
			break;
	}

	if (whole) {
		for (ModuleWidget* widget : APP->scene->rack->getModules()) {
			engine::Module* module = widget->getModule();
			if (module)
				nodes.insert(module->id);
		}
	}
	else {
		for (int64_t id : context)
			if (APP->engine->getModule(id))
				nodes.insert(id);
		for (int64_t id : extra)
			if (APP->engine->getModule(id))
				nodes.insert(id);
	}

	if (nodes.empty())
		return "```mermaid\nflowchart LR\n  empty[\"No modules\"]\n```";

	std::string text = "```mermaid\nflowchart LR\n";
	std::vector<int64_t> ordered(nodes.begin(), nodes.end());
	std::sort(ordered.begin(), ordered.end());
	std::string contextClass;
	for (int64_t id : ordered) {
		engine::Module* module = APP->engine->getModule(id);
		if (!module)
			continue;
		text += string::f("  m%lld[\"%s\"]\n", (long long) id, mermaidText(moduleLabel(module)).c_str());
		if (!whole && context.count(id)) {
			if (!contextClass.empty())
				contextClass += ",";
			contextClass += string::f("m%lld", (long long) id);
		}
	}
	for (const CableNote& note : cables) {
		engine::Module* outputModule = APP->engine->getModule(note.outputModuleId);
		std::string label = portName(outputModule, false, note.outputId);
		text += string::f("  m%lld -->|\"%s\"| m%lld\n", (long long) note.outputModuleId, mermaidText(label).c_str(), (long long) note.inputModuleId);
	}
	if (!contextClass.empty()) {
		text += "  classDef context stroke:#fafafa,stroke-width:2px\n";
		text += "  class " + contextClass + " context\n";
	}
	text += "```";
	return text;
}


static std::string describeSnapshot(const std::vector<int64_t>& contextIds) {
	if (!APP->engine || !APP->scene || !APP->scene->rack)
		return "The rack is not available.";

	std::set<int64_t> context(contextIds.begin(), contextIds.end());
	bool whole = true;
	for (int64_t id : context) {
		if (APP->engine->getModule(id)) {
			whole = false;
			break;
		}
	}

	std::vector<ModuleWidget*> widgets = APP->scene->rack->getModules();
	std::sort(widgets.begin(), widgets.end(), [](ModuleWidget* a, ModuleWidget* b) {
		if (a->box.pos.y != b->box.pos.y)
			return a->box.pos.y < b->box.pos.y;
		return a->box.pos.x < b->box.pos.x;
	});

	float left = 0.f;
	bool hasLeft = false;
	for (ModuleWidget* widget : widgets) {
		if (!hasLeft || widget->box.pos.x < left) {
			left = widget->box.pos.x;
			hasLeft = true;
		}
	}

	std::string text;
	text += string::f("Sample rate: %.0f Hz\n", APP->engine->getSampleRate());
	text += whole ? "Context: the whole patch.\n" : (contextSentence(contextIds) + "\n");
	text += "Voltages are one moment in time.\n";

	engine::Module* master = APP->engine->getMasterModule();
	if (master)
		text += "Master module: " + moduleLabel(master) + "\n";

	if (widgets.empty()) {
		text += "The rack has no modules.\n";
		return text;
	}

	std::set<int64_t> outside;
	std::vector<int64_t> cableIds = APP->engine->getCableIds();
	std::vector<engine::Cable*> cables;
	for (int64_t cableId : cableIds) {
		engine::Cable* cable = APP->engine->getCable(cableId);
		if (!cable || !cable->outputModule || !cable->inputModule)
			continue;
		bool touch = whole || context.count(cable->outputModule->id) || context.count(cable->inputModule->id);
		if (!touch)
			continue;
		cables.push_back(cable);
		if (!whole && !context.count(cable->outputModule->id))
			outside.insert(cable->outputModule->id);
		if (!whole && !context.count(cable->inputModule->id))
			outside.insert(cable->inputModule->id);
	}

	text += "\nModules:\n";
	for (ModuleWidget* widget : widgets) {
		engine::Module* module = widget->getModule();
		if (!module || !module->model)
			continue;
		bool inContext = whole || context.count(module->id);
		bool neighbor = outside.count(module->id);
		if (!inContext && !neighbor)
			continue;

		int hp = (int) std::round((widget->box.pos.x - left) / RACK_GRID_WIDTH);
		int row = (int) std::round(widget->box.pos.y / RACK_GRID_HEIGHT);
		text += string::f("\nModule id %lld: %s\n", (long long) module->id, moduleTitle(module).c_str());
		text += string::f("Row %d, %d HP from the left.\n", row + 1, hp);
		if (inContext)
			text += "This module is in the context.\n";
		else
			text += "This module is outside the context.\n";
		text += module->isBypassed() ? "Bypass: on.\n" : "Bypass: off.\n";

		if (!inContext)
			continue;

		text += "Outputs:";
		if (module->outputInfos.empty()) {
			text += " none.\n";
		}
		else {
			for (int i = 0; i < (int) module->outputInfos.size(); i++)
				text += " " + portName(module, false, i) + ".";
			text += "\n";
		}
		text += "Inputs:";
		if (module->inputInfos.empty()) {
			text += " none.\n";
		}
		else {
			for (int i = 0; i < (int) module->inputInfos.size(); i++)
				text += " " + portName(module, true, i) + ".";
			text += "\n";
		}

		bool wroteDiff = false;
		int listed = 0;
		for (engine::ParamQuantity* pq : module->paramQuantities) {
			if (!pq)
				continue;
			std::string label = pq->getLabel();
			if (label.empty())
				label = string::f("#%d", pq->paramId + 1);
			float range = std::fabs(pq->getMaxValue() - pq->getMinValue());
			float tolerance = std::max(1e-5f, range * 1e-5f);
			bool differs = std::fabs(pq->getValue() - pq->getDefaultValue()) > tolerance;
			if (!differs && listed > 40)
				continue;
			text += label + ": " + pq->getDisplayValueString() + pq->getUnit();
			if (differs)
				text += ". This value differs from the default.";
			text += "\n";
			if (differs)
				wroteDiff = true;
			listed++;
		}
		if (!wroteDiff)
			text += "Parameters that differ from the default: none.\n";
	}

	text += "\nCables:\n";
	if (cables.empty()) {
		text += "None.\n";
	}
	else {
		int shown = 0;
		for (engine::Cable* cable : cables) {
			if (shown >= 120) {
				text += "The cable list is truncated.\n";
				break;
			}
			std::string voltage = "no voltage";
			if (cable->outputId >= 0 && cable->outputId < (int) cable->outputModule->outputs.size())
				voltage = voltageText(cable->outputModule->outputs[cable->outputId]);
			text += moduleLabel(cable->outputModule) + " " + portName(cable->outputModule, false, cable->outputId);
			text += " output -> ";
			text += moduleLabel(cable->inputModule) + " " + portName(cable->inputModule, true, cable->inputId);
			text += " input, " + voltage + "\n";
			shown++;
		}
	}

	text += "\n" + signalMermaid(contextIds, std::vector<int64_t>()) + "\n";

	text += "\nInstalled modules you can add:\n";
	int catalog = 0;
	const char* prefer[] = {"Fundamental", "Core"};
	for (int p = 0; p < 2; p++) {
		plugin::Plugin* plugin = plugin::getPlugin(prefer[p]);
		if (!plugin)
			continue;
		for (plugin::Model* model : plugin->models) {
			if (!model || model->hidden)
				continue;
			text += string::f("Plugin %s, module %s, slug %s.\n", plugin->slug.c_str(), model->name.c_str(), model->slug.c_str());
			if (++catalog >= 80) {
				text += "The module list is truncated.\n";
				p = 2;
				break;
			}
		}
	}

	if (text.size() > MAX_SNAPSHOT_CHARS) {
		text.resize(MAX_SNAPSHOT_CHARS);
		text += "\nThe snapshot is truncated.\n";
	}
	return text;
}


static const char* variationFocus(int variation) {
	static const char* focuses[] = {
		"Change a frequency or a rate.",
		"Change a level or a mix.",
		"Add one cable.",
		"Remove one cable.",
		"Add one Fundamental or Core module.",
		"Change a shape or a mode.",
		"Change an attenuator.",
		"Move one cable to a different input."
	};
	int index = variation > 0 ? (variation - 1) % 8 : 0;
	return focuses[index];
}


static const int COMPLETION_TOKEN_BUDGET = 6000;


static bool reasoningType(const std::string& type) {
	std::string name = string::lowercase(type);
	return name == "reasoning" || name == "reasoning_text" || name == "thinking";
}


static std::string textField(json_t* object, const char* key) {
	if (!json_is_object(object))
		return "";
	json_t* value = json_object_get(object, key);
	if (json_is_string(value))
		return json_string_value(value);
	if (!json_is_object(value))
		return "";
	json_t* inner = json_object_get(value, "value");
	if (json_is_string(inner))
		return json_string_value(inner);
	inner = json_object_get(value, "content");
	if (json_is_string(inner))
		return json_string_value(inner);
	return "";
}


static std::string contentText(json_t* contentJ, int depth);


static std::string partText(json_t* partJ, int depth) {
	if (json_is_string(partJ))
		return json_string_value(partJ);
	if (!json_is_object(partJ) || depth > 4)
		return "";
	json_t* typeJ = json_object_get(partJ, "type");
	std::string type = json_is_string(typeJ) ? json_string_value(typeJ) : "";
	if (reasoningType(type))
		return "";
	std::string text = textField(partJ, "text");
	if (string::trim(text).empty())
		text = textField(partJ, "output_text");
	if (string::trim(text).empty())
		text = textField(partJ, "refusal");
	if (!string::trim(text).empty())
		return text;
	json_t* nested = json_object_get(partJ, "content");
	if (nested && nested != partJ)
		return contentText(nested, depth + 1);
	return "";
}


static std::string contentText(json_t* contentJ, int depth) {
	if (!contentJ || depth > 4)
		return "";
	if (json_is_string(contentJ))
		return json_string_value(contentJ);
	if (json_is_object(contentJ))
		return partText(contentJ, depth);
	if (!json_is_array(contentJ))
		return "";
	std::string text;
	size_t index;
	json_t* partJ;
	json_array_foreach(contentJ, index, partJ)
		text += partText(partJ, depth);
	return text;
}


static std::string messageVisibleText(json_t* messageJ) {
	if (json_is_string(messageJ))
		return json_string_value(messageJ);
	if (!json_is_object(messageJ))
		return "";
	std::string text = contentText(json_object_get(messageJ, "content"), 0);
	if (!string::trim(text).empty())
		return text;
	text = textField(messageJ, "output_text");
	if (!string::trim(text).empty())
		return text;
	return textField(messageJ, "refusal");
}


static std::string outputItemText(json_t* itemJ) {
	if (!json_is_object(itemJ))
		return "";
	json_t* typeJ = json_object_get(itemJ, "type");
	std::string type = json_is_string(typeJ) ? json_string_value(typeJ) : "";
	if (reasoningType(type))
		return "";
	std::string text = contentText(json_object_get(itemJ, "content"), 0);
	if (!string::trim(text).empty())
		return text;
	text = textField(itemJ, "output_text");
	if (!string::trim(text).empty())
		return text;
	std::string name = string::lowercase(type);
	if (name == "output_text" || name == "text" || name.empty())
		return textField(itemJ, "text");
	return "";
}


static std::string responseVisibleText(json_t* rootJ) {
	if (!json_is_object(rootJ))
		return "";
	json_t* choiceJ = json_array_get(json_object_get(rootJ, "choices"), 0);
	std::string text;
	if (json_is_object(choiceJ)) {
		text = messageVisibleText(json_object_get(choiceJ, "message"));
		if (string::trim(text).empty())
			text = textField(choiceJ, "text");
		if (string::trim(text).empty())
			text = textField(choiceJ, "output_text");
	}
	if (string::trim(text).empty())
		text = textField(rootJ, "output_text");
	if (!string::trim(text).empty())
		return string::trim(text);

	json_t* outputJ = json_object_get(rootJ, "output");
	if (!json_is_array(outputJ))
		return "";
	std::string joined;
	size_t index;
	json_t* itemJ;
	json_array_foreach(outputJ, index, itemJ) {
		std::string piece = outputItemText(itemJ);
		if (string::trim(piece).empty())
			continue;
		if (!joined.empty())
			joined += "\n";
		joined += piece;
	}
	return string::trim(joined);
}


static void appendObjectKeys(json_t* object, std::vector<std::string>& keys) {
	if (!json_is_object(object))
		return;
	void* iter = json_object_iter(object);
	while (iter) {
		const char* key = json_object_iter_key(iter);
		if (key && key[0]) {
			std::string name = key;
			std::string lower = string::lowercase(name);
			bool secret = lower == "authorization" || lower == "api_key" || lower == "apikey" || lower == "api-key";
			if (!secret) {
				bool found = false;
				for (const std::string& have : keys) {
					if (have == name) {
						found = true;
						break;
					}
				}
				if (!found)
					keys.push_back(name);
			}
		}
		iter = json_object_iter_next(object, iter);
	}
}


static std::string noTextMessage(json_t* rootJ) {
	std::vector<std::string> keys;
	json_t* choiceJ = json_array_get(json_object_get(rootJ, "choices"), 0);
	json_t* messageJ = json_is_object(choiceJ) ? json_object_get(choiceJ, "message") : NULL;
	appendObjectKeys(messageJ, keys);
	appendObjectKeys(choiceJ, keys);
	appendObjectKeys(rootJ, keys);
	json_t* contentJ = json_is_object(messageJ) ? json_object_get(messageJ, "content") : NULL;
	if (json_is_array(contentJ)) {
		size_t index;
		json_t* partJ;
		json_array_foreach(contentJ, index, partJ) {
			appendObjectKeys(partJ, keys);
			if (index >= 2)
				break;
		}
	}
	else if (json_is_object(contentJ)) {
		appendObjectKeys(contentJ, keys);
	}
	json_t* outputJ = json_object_get(rootJ, "output");
	if (json_is_array(outputJ))
		appendObjectKeys(json_array_get(outputJ, 0), keys);
	if (keys.empty())
		return "The response has no text.";

	std::string sentence = "JSON keys:";
	int words = 2;
	for (size_t i = 0; i < keys.size(); i++) {
		bool more = i + 1 < keys.size();
		int need = more ? 3 : 1;
		if (words + need > 25) {
			sentence += " and more.";
			return "The response has no text. " + sentence;
		}
		sentence += " " + keys[i];
		if (more)
			sentence += ",";
		words += 1;
	}
	sentence += ".";
	return "The response has no text. " + sentence;
}


static bool boundedFamily(const std::string& id, const char* family) {
	std::string needle = family;
	size_t pos = 0;
	while ((pos = id.find(needle, pos)) != std::string::npos) {
		if (pos == 0 || id[pos - 1] == '/' || id[pos - 1] == ':' || id[pos - 1] == '-' || id[pos - 1] == '_' || id[pos - 1] == ' ')
			return true;
		pos += 1;
	}
	return false;
}


static bool modelUsesFixedDefaults(const std::string& model) {
	std::string id = string::lowercase(string::trim(model));
	if (id.find("luna") != std::string::npos)
		return true;
	const char* families[] = {"gpt-5", "gpt-4.1", "o1", "o3", "o4"};
	for (const char* family : families) {
		if (boundedFamily(id, family))
			return true;
	}
	return false;
}


static bool modelUsesCompletionTokenLimit(const std::string& model) {
	return modelUsesFixedDefaults(model);
}


static bool modelOmitsTemperature(const std::string& model) {
	return modelUsesFixedDefaults(model);
}


static bool tokenFieldFromError(const std::string& body, bool* completionTokens) {
	std::string text = string::lowercase(body);
	if (text.find("unsupported parameter") == std::string::npos)
		return false;
	bool askCompletion = text.find("use 'max_completion_tokens'") != std::string::npos
		|| text.find("use \"max_completion_tokens\"") != std::string::npos
		|| text.find("use max_completion_tokens") != std::string::npos;
	bool askMax = text.find("use 'max_tokens'") != std::string::npos
		|| text.find("use \"max_tokens\"") != std::string::npos
		|| text.find("use max_tokens") != std::string::npos;
	if (askCompletion == askMax)
		return false;
	*completionTokens = askCompletion;
	return true;
}


static bool temperatureDefaultOnlyError(const std::string& body) {
	std::string text = string::lowercase(body);
	return text.find("temperature") != std::string::npos
		&& text.find("does not support") != std::string::npos
		&& text.find("only the default") != std::string::npos
		&& text.find("is supported") != std::string::npos;
}


static void completeJob(const std::shared_ptr<Job>& job, bool permute, bool ok, const std::string& text) {
	std::lock_guard<std::mutex> lock(job->mutex);
	job->busy = false;
	job->ready = true;
	job->ok = ok;
	job->permute = permute;
	job->text = text;
}


static bool reasoningEffortRejected(const std::string& body) {
	std::string text = string::lowercase(body);
	if (text.find("reasoning_effort") == std::string::npos)
		return false;
	return text.find("unsupported") != std::string::npos
		|| text.find("not supported") != std::string::npos
		|| text.find("unknown") != std::string::npos
		|| text.find("does not support") != std::string::npos
		|| text.find("invalid") != std::string::npos;
}


static std::string chatRequestBody(const std::string& model, const std::string& systemPrompt, const std::string& userPrompt, bool permute, bool completionTokens, bool includeTemperature, bool lowReasoning) {
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "model", json_string(model.c_str()));
	if (includeTemperature)
		json_object_set_new(rootJ, "temperature", json_real(permute ? 0.9 : 0.2));
	if (lowReasoning)
		json_object_set_new(rootJ, "reasoning_effort", json_string("low"));
	const char* limitField = completionTokens ? "max_completion_tokens" : "max_tokens";
	int limit = completionTokens ? COMPLETION_TOKEN_BUDGET : (permute ? 900 : 1000);
	json_object_set_new(rootJ, limitField, json_integer(limit));

	json_t* messagesJ = json_array();
	json_t* systemJ = json_object();
	json_object_set_new(systemJ, "role", json_string("system"));
	json_object_set_new(systemJ, "content", json_string(systemPrompt.c_str()));
	json_array_append_new(messagesJ, systemJ);

	json_t* userJ = json_object();
	json_object_set_new(userJ, "role", json_string("user"));
	json_object_set_new(userJ, "content", json_stringn(userPrompt.c_str(), userPrompt.size()));
	json_array_append_new(messagesJ, userJ);
	json_object_set_new(rootJ, "messages", messagesJ);

	char* reqStr = json_dumps(rootJ, JSON_COMPACT);
	json_decref(rootJ);
	if (!reqStr)
		return "";
	std::string body = reqStr;
	std::free(reqStr);
	return body;
}


static void storeResponse(const std::shared_ptr<Job>& job, bool permute, long httpStatus, const std::string& error, const std::string& response) {
	if (!error.empty()) {
		completeJob(job, permute, false, "The request failed. " + error);
		return;
	}

	json_error_t jsonError;
	json_t* responseJ = json_loads(response.c_str(), 0, &jsonError);
	if (!responseJ) {
		completeJob(job, permute, false, "The response is not valid.");
		return;
	}
	DEFER({json_decref(responseJ);});

	json_t* errorJ = json_object_get(responseJ, "error");
	if (json_is_object(errorJ)) {
		json_t* messageJ = json_object_get(errorJ, "message");
		std::string text = "The request failed.";
		if (json_is_string(messageJ))
			text += " " + std::string(json_string_value(messageJ));
		completeJob(job, permute, false, text);
		return;
	}
	if (httpStatus >= 400) {
		completeJob(job, permute, false, string::f("The request failed. HTTP %ld.", httpStatus));
		return;
	}

	std::string content = responseVisibleText(responseJ);
	if (content.empty()) {
		completeJob(job, permute, false, noTextMessage(responseJ));
		return;
	}
	completeJob(job, permute, true, content);
}


static void requestModel(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt, bool permute) {
	try {
		bool completionTokens = modelUsesCompletionTokenLimit(model);
		bool includeTemperature = !modelOmitsTemperature(model);
		bool lowReasoning = completionTokens;
		for (int attempt = 0; attempt < 3; attempt++) {
			std::string body = chatRequestBody(model, systemPrompt, userPrompt, permute, completionTokens, includeTemperature, lowReasoning);
			if (body.empty()) {
				completeJob(job, permute, false, "The request failed.");
				return;
			}

			std::map<std::string, std::string> headers;
			headers["Accept"] = "application/json";
			headers["Content-Type"] = "application/json";
			if (!key.empty())
				headers["Authorization"] = "Bearer " + key;

			long httpStatus = 0;
			std::string error;
			std::string response = network::request(network::METHOD_POST, url, body, headers, 90, &httpStatus, &error);
			if (attempt < 2 && httpStatus >= 400) {
				bool retry = false;
				bool nextCompletion = completionTokens;
				if (tokenFieldFromError(response, &nextCompletion) && nextCompletion != completionTokens) {
					completionTokens = nextCompletion;
					lowReasoning = completionTokens;
					retry = true;
				}
				if (includeTemperature && temperatureDefaultOnlyError(response)) {
					includeTemperature = false;
					retry = true;
				}
				if (lowReasoning && reasoningEffortRejected(response)) {
					lowReasoning = false;
					retry = true;
				}
				if (retry)
					continue;
			}
			storeResponse(job, permute, httpStatus, error, response);
			return;
		}
	}
	catch (const std::exception&) {
		completeJob(job, permute, false, "The request failed.");
	}
	catch (...) {
		completeJob(job, permute, false, "The request failed.");
	}
}


static json_t* jsonPick(json_t* object, const char* a, const char* b = NULL, const char* c = NULL) {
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


static bool parseModuleRef(json_t* value, int64_t* id, bool* isNew) {
	*id = -1;
	*isNew = false;
	if (!value)
		return false;
	if (json_is_string(value)) {
		std::string text = string::trim(json_string_value(value));
		if (equalFold(text, "new")) {
			*isNew = true;
			return true;
		}
		char* end = NULL;
		long long number = std::strtoll(text.c_str(), &end, 10);
		if (!end || end == text.c_str() || *end != '\0')
			return false;
		*id = (int64_t) number;
		return true;
	}
	if (json_is_integer(value)) {
		*id = (int64_t) json_integer_value(value);
		return true;
	}
	if (json_is_real(value)) {
		*id = (int64_t) std::llround(json_real_value(value));
		return true;
	}
	return false;
}


static std::string extractJsonObject(const std::string& text) {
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


static int findPortId(engine::Module* module, bool input, const std::string& label) {
	if (!module)
		return -1;
	std::string want = string::trim(label);
	if (want.empty())
		return -1;
	const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
	for (int i = 0; i < (int) infos.size(); i++) {
		if (!infos[i])
			continue;
		if (equalFold(infos[i]->name, want) || equalFold(infos[i]->getFullName(), want))
			return i;
	}
	std::string digits = want;
	if (!digits.empty() && digits[0] == '#')
		digits = digits.substr(1);
	if (digits.empty())
		return -1;
	char* end = NULL;
	long number = std::strtol(digits.c_str(), &end, 10);
	if (!end || *end != '\0')
		return -1;
	if (number >= 1 && number <= (long) infos.size())
		return (int) number - 1;
	if (number >= 0 && number < (long) infos.size())
		return (int) number;
	return -1;
}


static int findParamId(engine::Module* module, const std::string& label) {
	if (!module)
		return -1;
	std::string want = string::trim(label);
	if (want.empty())
		return -1;
	for (int i = 0; i < (int) module->paramQuantities.size(); i++) {
		engine::ParamQuantity* pq = module->paramQuantities[i];
		if (!pq)
			continue;
		if (equalFold(pq->getLabel(), want) || equalFold(pq->name, want))
			return i;
	}
	std::string digits = want;
	if (!digits.empty() && digits[0] == '#')
		digits = digits.substr(1);
	char* end = NULL;
	long number = std::strtol(digits.c_str(), &end, 10);
	if (!end || end == digits.c_str() || *end != '\0')
		return -1;
	if (number >= 1 && number <= (long) module->paramQuantities.size())
		return (int) number - 1;
	return -1;
}


static plugin::Plugin* findPlugin(const std::string& slug) {
	if (slug.empty())
		return NULL;
	plugin::Plugin* exact = plugin::getPlugin(slug);
	if (exact)
		return exact;
	for (plugin::Plugin* plugin : plugin::plugins) {
		if (plugin && equalFold(plugin->slug, slug))
			return plugin;
	}
	return NULL;
}


static plugin::Model* findInstalledModel(const std::string& pluginSlug, const std::string& modelSlug) {
	std::string wantModel = string::trim(modelSlug);
	if (wantModel.empty())
		return NULL;
	std::vector<plugin::Plugin*> plugins;
	if (!string::trim(pluginSlug).empty()) {
		plugin::Plugin* plugin = findPlugin(pluginSlug);
		if (!plugin)
			return NULL;
		plugins.push_back(plugin);
	}
	else {
		plugin::Plugin* fundamental = plugin::getPlugin("Fundamental");
		plugin::Plugin* core = plugin::getPlugin("Core");
		if (fundamental)
			plugins.push_back(fundamental);
		if (core)
			plugins.push_back(core);
		for (plugin::Plugin* plugin : plugin::plugins) {
			if (!plugin)
				continue;
			if (plugin == fundamental || plugin == core)
				continue;
			plugins.push_back(plugin);
		}
	}
	for (plugin::Plugin* plugin : plugins) {
		for (plugin::Model* model : plugin->models) {
			if (!model)
				continue;
			if (equalFold(model->slug, wantModel) || equalFold(model->name, wantModel))
				return model;
		}
	}
	return NULL;
}


static engine::Module* resolveModule(int64_t id, bool isNew, int64_t lastAddedId) {
	if (isNew)
		id = lastAddedId;
	if (id < 0 || !APP->engine)
		return NULL;
	return APP->engine->getModule(id);
}


static Vec anchorPos(const std::vector<int64_t>& contextIds) {
	ModuleWidget* anchor = NULL;
	float right = 0.f;
	if (!APP->scene || !APP->scene->rack)
		return RACK_OFFSET;
	auto consider = [&](ModuleWidget* widget) {
		if (!widget)
			return;
		float edge = widget->box.pos.x + widget->box.size.x;
		if (!anchor || edge > right) {
			anchor = widget;
			right = edge;
		}
	};
	for (int64_t id : contextIds)
		consider(APP->scene->rack->getModule(id));
	if (!anchor) {
		for (ModuleWidget* widget : APP->scene->rack->getModules())
			consider(widget);
	}
	if (!anchor)
		return RACK_OFFSET;
	return Vec(right, anchor->box.pos.y);
}


struct EditResult {
	std::string text;
	std::string summary;
	std::string explanation;
	bool changed = false;
	std::vector<ChainStep> steps;
};


static void pushFail(EditResult& result, std::vector<std::string>& rejects, const std::string& title) {
	rejects.emplace_back(title);
	ChainStep step;
	step.state = STEP_FAIL;
	step.title = title;
	result.steps.push_back(step);
}


static void pushOk(EditResult& result, std::vector<std::string>& changes, const std::string& title) {
	changes.emplace_back(title);
	result.summary += title + " ";
	ChainStep step;
	step.state = STEP_OK;
	step.title = title;
	result.steps.push_back(step);
}


static EditResult applyPermutation(const std::string& modelText, const std::vector<int64_t>& contextIds) {
	EditResult result;
	std::string jsonText = extractJsonObject(modelText);
	json_error_t error;
	json_t* rootJ = jsonText.empty() ? NULL : json_loads(jsonText.c_str(), 0, &error);
	if (!rootJ) {
		std::string fallback = redactKey(string::trim(modelText));
		if (fallback.size() > 1200)
			fallback.resize(1200);
		if (fallback.empty())
			result.text = "The response is not valid.\nThe patch is the same.\n\n" + signalMermaid(contextIds, std::vector<int64_t>());
		else
			result.text = fallback + "\nThe patch is the same.\n\n" + signalMermaid(contextIds, std::vector<int64_t>());
		return result;
	}
	DEFER({json_decref(rootJ);});

	std::string explanation;
	json_t* explanationJ = jsonPick(rootJ, "explanation", "summary", "message");
	if (json_is_string(explanationJ))
		explanation = redactKey(json_string_value(explanationJ));

	json_t* actionsJ = jsonPick(rootJ, "actions", "edits", "commands");
	if (!json_is_array(actionsJ)) {
		result.explanation = explanation;
		ChainStep same;
		same.state = STEP_OK;
		same.title = "The patch is the same.";
		result.steps.push_back(same);
		if (explanation.empty())
			result.text = "The response is not valid.\nThe patch is the same.";
		else
			result.text = explanation + "\nThe patch is the same.";
		result.text += "\n\n" + signalMermaid(contextIds, std::vector<int64_t>());
		return result;
	}

	bool truncated = json_array_size(actionsJ) > MAX_ACTIONS;
	size_t limit = std::min((size_t) MAX_ACTIONS, json_array_size(actionsJ));
	history::ComplexAction* complex = new history::ComplexAction;
	complex->name = "permute patch";
	int64_t lastAddedId = -1;
	std::vector<int64_t> addedIds;
	std::vector<std::string> changes;
	std::vector<std::string> rejects;
	Vec cursor = anchorPos(contextIds);
	int applied = 0;

	for (size_t i = 0; i < limit; i++) {
		json_t* actionJ = json_array_get(actionsJ, i);
		if (!json_is_object(actionJ)) {
			pushFail(result, rejects, "One action is not valid.");
			continue;
		}
		json_t* opJ = jsonPick(actionJ, "op", "type", "action");
		if (!json_is_string(opJ)) {
			pushFail(result, rejects, "One action is not valid.");
			continue;
		}
		std::string op = string::lowercase(json_string_value(opJ));
		op.erase(std::remove(op.begin(), op.end(), '_'), op.end());
		op.erase(std::remove(op.begin(), op.end(), '-'), op.end());
		op.erase(std::remove(op.begin(), op.end(), ' '), op.end());

		try {
			if (op == "setparam" || op == "param") {
				int64_t moduleId = -1;
				bool isNew = false;
				if (!parseModuleRef(jsonPick(actionJ, "moduleId", "module", "id"), &moduleId, &isNew)) {
					pushFail(result, rejects, "A module is missing.");
					continue;
				}
				engine::Module* module = resolveModule(moduleId, isNew, lastAddedId);
				if (!module) {
					pushFail(result, rejects, "A module is missing.");
					continue;
				}
				json_t* paramJ = jsonPick(actionJ, "param", "parameter", "name");
				if (!json_is_string(paramJ)) {
					pushFail(result, rejects, "A parameter is missing.");
					continue;
				}
				int paramId = findParamId(module, json_string_value(paramJ));
				if (paramId < 0 || paramId >= (int) module->paramQuantities.size()) {
					pushFail(result, rejects, "A parameter is missing.");
					continue;
				}
				engine::ParamQuantity* pq = module->getParamQuantity(paramId);
				if (!pq) {
					pushFail(result, rejects, "A parameter is missing.");
					continue;
				}
				float oldValue = pq->getValue();
				json_t* valueJ = jsonPick(actionJ, "value", "display", "text");
				if (json_is_string(valueJ))
					pq->setDisplayValueString(json_string_value(valueJ));
				else if (json_is_number(valueJ))
					pq->setDisplayValue((float) json_number_value(valueJ));
				else {
					pushFail(result, rejects, "A parameter value is missing.");
					continue;
				}
				float newValue = pq->getValue();
				if (std::fabs(newValue - oldValue) <= 1e-6f)
					continue;
				history::ParamChange* change = new history::ParamChange;
				change->moduleId = module->id;
				change->paramId = paramId;
				change->oldValue = oldValue;
				change->newValue = newValue;
				complex->push(change);
				pushOk(result, changes, "The " + moduleLabel(module) + " " + pq->getLabel() + " is " + pq->getDisplayValueString() + pq->getUnit() + ".");
				applied++;
			}
			else if (op == "addcable" || op == "connect" || op == "cable") {
				int64_t outputModuleId = -1;
				int64_t inputModuleId = -1;
				bool outputNew = false;
				bool inputNew = false;
				if (!parseModuleRef(jsonPick(actionJ, "outputModuleId", "fromModule", "outputModule"), &outputModuleId, &outputNew)
					|| !parseModuleRef(jsonPick(actionJ, "inputModuleId", "toModule", "inputModule"), &inputModuleId, &inputNew)) {
					pushFail(result, rejects, "A module is missing.");
					continue;
				}
				engine::Module* outputModule = resolveModule(outputModuleId, outputNew, lastAddedId);
				engine::Module* inputModule = resolveModule(inputModuleId, inputNew, lastAddedId);
				if (!outputModule || !inputModule) {
					pushFail(result, rejects, "A module is missing.");
					continue;
				}
				json_t* outputJ = jsonPick(actionJ, "output", "outputPort", "from");
				json_t* inputJ = jsonPick(actionJ, "input", "inputPort", "to");
				if (!json_is_string(outputJ) || !json_is_string(inputJ)) {
					pushFail(result, rejects, "A port is missing.");
					continue;
				}
				int outputId = findPortId(outputModule, false, json_string_value(outputJ));
				int inputId = findPortId(inputModule, true, json_string_value(inputJ));
				if (outputId < 0 || inputId < 0) {
					pushFail(result, rejects, "A port is missing.");
					continue;
				}
				bool exists = false;
				for (CableWidget* widget : APP->scene->rack->getCompleteCables()) {
					engine::Cable* cable = widget->cable;
					if (!cable)
						continue;
					if (cable->outputModule == outputModule && cable->outputId == outputId && cable->inputModule == inputModule && cable->inputId == inputId)
						exists = true;
				}
				if (exists)
					continue;
				engine::Cable* cable = new engine::Cable;
				cable->outputModule = outputModule;
				cable->outputId = outputId;
				cable->inputModule = inputModule;
				cable->inputId = inputId;
				APP->engine->addCable(cable);
				CableWidget* widget = new CableWidget;
				try {
					widget->setCable(cable);
				}
				catch (Exception&) {
					APP->engine->removeCable(cable);
					delete cable;
					delete widget;
					pushFail(result, rejects, "A port is missing.");
					continue;
				}
				widget->color = APP->scene->rack->getNextCableColor();
				APP->scene->rack->addCable(widget);
				history::CableAdd* add = new history::CableAdd;
				add->setCable(widget);
				complex->push(add);
				pushOk(result, changes, "A cable connects " + moduleLabel(outputModule) + " " + portName(outputModule, false, outputId) + " to " + moduleLabel(inputModule) + " " + portName(inputModule, true, inputId) + ".");
				applied++;
			}
			else if (op == "removecable" || op == "disconnect") {
				int64_t outputModuleId = -1;
				int64_t inputModuleId = -1;
				bool outputNew = false;
				bool inputNew = false;
				if (!parseModuleRef(jsonPick(actionJ, "outputModuleId", "fromModule", "outputModule"), &outputModuleId, &outputNew)
					|| !parseModuleRef(jsonPick(actionJ, "inputModuleId", "toModule", "inputModule"), &inputModuleId, &inputNew)) {
					pushFail(result, rejects, "A module is missing.");
					continue;
				}
				engine::Module* outputModule = resolveModule(outputModuleId, outputNew, lastAddedId);
				engine::Module* inputModule = resolveModule(inputModuleId, inputNew, lastAddedId);
				if (!outputModule || !inputModule) {
					pushFail(result, rejects, "A module is missing.");
					continue;
				}
				json_t* outputJ = jsonPick(actionJ, "output", "outputPort", "from");
				json_t* inputJ = jsonPick(actionJ, "input", "inputPort", "to");
				if (!json_is_string(outputJ) || !json_is_string(inputJ)) {
					pushFail(result, rejects, "A port is missing.");
					continue;
				}
				int outputId = findPortId(outputModule, false, json_string_value(outputJ));
				int inputId = findPortId(inputModule, true, json_string_value(inputJ));
				if (outputId < 0 || inputId < 0) {
					pushFail(result, rejects, "A port is missing.");
					continue;
				}
				CableWidget* found = NULL;
				for (CableWidget* widget : APP->scene->rack->getCompleteCables()) {
					engine::Cable* cable = widget->cable;
					if (!cable)
						continue;
					if (cable->outputModule == outputModule && cable->outputId == outputId && cable->inputModule == inputModule && cable->inputId == inputId) {
						found = widget;
						break;
					}
				}
				if (!found) {
					pushFail(result, rejects, "The cable is missing.");
					continue;
				}
				std::string sentence = "Rack removes the cable from " + moduleLabel(outputModule) + " " + portName(outputModule, false, outputId) + " to " + moduleLabel(inputModule) + " " + portName(inputModule, true, inputId) + ".";
				history::CableRemove* remove = new history::CableRemove;
				remove->setCable(found);
				complex->push(remove);
				APP->scene->rack->removeCable(found);
				delete found;
				pushOk(result, changes, sentence);
				applied++;
			}
			else if (op == "addmodule" || op == "module") {
				json_t* slugJ = jsonPick(actionJ, "slug", "model", "module");
				json_t* pluginJ = jsonPick(actionJ, "plugin", "pluginSlug", "brand");
				if (!json_is_string(slugJ)) {
					pushFail(result, rejects, "The module is not installed.");
					continue;
				}
				std::string pluginSlug = json_is_string(pluginJ) ? json_string_value(pluginJ) : "";
				plugin::Model* model = findInstalledModel(pluginSlug, json_string_value(slugJ));
				if (!model) {
					pushFail(result, rejects, "The module is not installed.");
					continue;
				}
				engine::Module* module = model->createModule();
				if (!module) {
					pushFail(result, rejects, "The module is not installed.");
					continue;
				}
				APP->engine->addModule(module);
				ModuleWidget* widget = model->createModuleWidget(module);
				try {
					APP->scene->rack->setModulePosNearest(widget, cursor);
					APP->scene->rack->addModule(widget);
				}
				catch (Exception&) {
					delete widget;
					pushFail(result, rejects, "The module is not installed.");
					continue;
				}
				cursor = Vec(widget->box.pos.x + widget->box.size.x, widget->box.pos.y);
				history::ModuleAdd* add = new history::ModuleAdd;
				add->setModule(widget);
				complex->push(add);
				lastAddedId = module->id;
				addedIds.push_back(module->id);
				pushOk(result, changes, "The module " + moduleLabel(module) + " is on the rack.");
				applied++;
			}
			else {
				pushFail(result, rejects, "One action is not valid.");
			}
		}
		catch (Exception&) {
			pushFail(result, rejects, "One action is not valid.");
		}
	}

	if (complex->isEmpty())
		delete complex;
	else
		APP->history->push(complex);

	result.changed = applied > 0;
	result.explanation = explanation;
	std::string body;
	if (!explanation.empty())
		body += explanation + "\n";
	for (const std::string& change : changes)
		body += change + "\n";
	if (truncated) {
		body += "Rack applies the first 8 actions.\n";
		ChainStep step;
		step.state = STEP_OK;
		step.title = "Rack applies the first 8 actions.";
		result.steps.push_back(step);
	}
	if (!rejects.empty())
		body += string::f("Rack rejects %d actions. A module or a port is missing.\n", (int) rejects.size());
	if (!result.changed) {
		body += "The patch is the same.\n";
		ChainStep step;
		step.state = STEP_OK;
		step.title = "The patch is the same.";
		result.steps.push_back(step);
	}
	else {
		body += "Undo restores the previous patch.\n";
		ChainStep step;
		step.state = STEP_OK;
		step.title = "Undo restores the previous patch.";
		result.steps.push_back(step);
	}
	body += "\n" + signalMermaid(contextIds, addedIds);
	result.text = body;
	return result;
}

// Chain of thought in the transcript. A summary line opens into steps.
// Each step has a status mark and optional detail.


static bool prepareNotes(NVGcontext* vg) {
	if (!vg || !APP->window)
		return false;
	std::shared_ptr<Font> font = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
	if (!font || font->handle < 0)
		return false;
	nvgFontFaceId(vg, font->handle);
	nvgFontSize(vg, NOTES_FONT_SIZE);
	nvgTextLineHeight(vg, 1.25f);
	nvgFillColor(vg, NOTES_FG);
	return true;
}


static float notesTextHeight(NVGcontext* vg, float width, const std::string& text) {
	if (text.empty())
		return NOTES_FONT_SIZE;
	float bounds[4];
	nvgTextBoxBounds(vg, 0.f, 0.f, std::max(8.f, width), text.c_str(), NULL, bounds);
	return std::max(NOTES_FONT_SIZE, bounds[3] - bounds[1]);
}


static float notesTextWidth(NVGcontext* vg, const char* text) {
	if (!text || !text[0])
		return 0.f;
	float bounds[4];
	nvgTextBounds(vg, 0.f, 0.f, text, NULL, bounds);
	return bounds[2] - bounds[0];
}


static void drawStepMark(NVGcontext* vg, float x, float y, StepState state, bool open, bool summary) {
	float cy = y + 7.f;
	nvgStrokeColor(vg, NOTES_FG);
	nvgFillColor(vg, NOTES_FG);
	nvgStrokeWidth(vg, 1.f);
	nvgLineCap(vg, NVG_ROUND);
	nvgLineJoin(vg, NVG_ROUND);
	if (summary) {
		nvgBeginPath(vg);
		if (open) {
			nvgMoveTo(vg, x, cy - 2.5f);
			nvgLineTo(vg, x + 7.f, cy - 2.5f);
			nvgLineTo(vg, x + 3.5f, cy + 2.5f);
		}
		else {
			nvgMoveTo(vg, x, cy - 3.5f);
			nvgLineTo(vg, x + 5.f, cy);
			nvgLineTo(vg, x, cy + 3.5f);
		}
		nvgClosePath(vg);
		nvgFill(vg);
		return;
	}
	if (state == STEP_WAIT) {
		nvgBeginPath(vg);
		nvgCircle(vg, x + 3.5f, cy, 2.2f);
		nvgStroke(vg);
	}
	else if (state == STEP_RUN) {
		nvgBeginPath(vg);
		nvgCircle(vg, x + 3.5f, cy, 2.6f);
		nvgFill(vg);
	}
	else if (state == STEP_OK) {
		nvgBeginPath(vg);
		nvgMoveTo(vg, x, cy);
		nvgLineTo(vg, x + 2.4f, cy + 2.6f);
		nvgLineTo(vg, x + 7.f, cy - 3.2f);
		nvgStroke(vg);
	}
	else {
		nvgBeginPath(vg);
		nvgMoveTo(vg, x, cy - 3.f);
		nvgLineTo(vg, x + 7.f, cy + 3.f);
		nvgMoveTo(vg, x + 7.f, cy - 3.f);
		nvgLineTo(vg, x, cy + 3.f);
		nvgStroke(vg);
	}
}


struct ChainHit {
	int line = -1;
	int step = -1;
	math::Rect box;
};


struct Transcript : widget::Widget {
	std::vector<ChatLine>* lines = NULL;
	int* revision = NULL;
	int seenRevision = -1;
	bool forcePin = false;
	std::function<void(int, int)> onToggle;
	std::vector<ChainHit> hits;

	float paintChain(NVGcontext* vg, const ChatLine& line, int lineIndex, float x, float y, float width, bool paint) {
		float textW = std::max(20.f, width - 16.f);
		std::string summary = line.summary.empty() ? "The request is in progress." : line.summary;
		float summaryH = notesTextHeight(vg, textW, summary);
		float rowH = std::max(16.f, summaryH);
		if (paint) {
			drawStepMark(vg, x, y, line.summaryState, line.open, true);
			nvgFillColor(vg, NOTES_FG);
			nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
			nvgTextBox(vg, x + 14.f, y + 1.f, textW, summary.c_str(), NULL);
			ChainHit hit;
			hit.line = lineIndex;
			hit.step = -1;
			hit.box = math::Rect(math::Vec(x, y), math::Vec(width, rowH));
			hits.push_back(hit);
		}
		y += rowH + 3.f;
		if (!line.open)
			return y;

		float lineTop = y;
		if (paint && !line.steps.empty()) {
			float cursor = y;
			for (int s = 0; s < (int) line.steps.size(); s++) {
				const ChainStep& step = line.steps[s];
				float bodyW = std::max(20.f, width - 30.f);
				cursor += std::max(16.f, notesTextHeight(vg, bodyW, step.title)) + 2.f;
				if (step.open && !step.detail.empty())
					cursor += notesTextHeight(vg, bodyW, step.detail) + 4.f;
			}
			NVGcolor rule = NOTES_FG;
			rule.a = 0.35f;
			nvgBeginPath(vg);
			nvgMoveTo(vg, x + 10.f, lineTop);
			nvgLineTo(vg, x + 10.f, std::max(lineTop, cursor - 6.f));
			nvgStrokeColor(vg, rule);
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}
		for (int s = 0; s < (int) line.steps.size(); s++) {
			const ChainStep& step = line.steps[s];
			float bodyW = std::max(20.f, width - 30.f);
			float titleH = notesTextHeight(vg, bodyW, step.title);
			float stepH = std::max(16.f, titleH);
			if (paint) {
				drawStepMark(vg, x + 14.f, y, step.state, step.open, false);
				nvgFillColor(vg, NOTES_FG);
				nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
				nvgTextBox(vg, x + 28.f, y + 1.f, bodyW, step.title.c_str(), NULL);
				if (!step.detail.empty()) {
					ChainHit hit;
					hit.line = lineIndex;
					hit.step = s;
					hit.box = math::Rect(math::Vec(x, y), math::Vec(width, stepH));
					hits.push_back(hit);
				}
			}
			y += stepH + 2.f;
			if (step.open && !step.detail.empty()) {
				float detailH = notesTextHeight(vg, bodyW, step.detail);
				if (paint) {
					nvgFillColor(vg, NOTES_FG);
					nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
					nvgTextBox(vg, x + 28.f, y, bodyW, step.detail.c_str(), NULL);
				}
				y += detailH + 4.f;
			}
		}
		return y;
	}

	float layoutContent(NVGcontext* vg, bool paint) {
		if (paint)
			hits.clear();
		bool fontOk = false;
		if (vg) {
			nvgSave(vg);
			fontOk = prepareNotes(vg);
		}
		if (!lines || lines->empty()) {
			if (paint && fontOk) {
				nvgFillColor(vg, NOTES_FG);
				nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
				nvgText(vg, 8.f, 8.f, "The transcript is empty.", NULL);
			}
			if (vg)
				nvgRestore(vg);
			return 28.f;
		}
		float y = 6.f;
		float width = std::max(40.f, box.size.x - 12.f);
		for (int i = 0; i < (int) lines->size(); i++) {
			const ChatLine& line = (*lines)[i];
			if (!line.chain) {
				float textW = std::max(20.f, width - 4.f);
				float textH = fontOk ? notesTextHeight(vg, textW, line.text) : NOTES_FONT_SIZE;
				if (paint && fontOk) {
					nvgFillColor(vg, NOTES_FG);
					nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
					nvgTextBox(vg, 8.f, y, textW, line.text.c_str(), NULL);
				}
				y += textH + 8.f;
				continue;
			}
			if (!fontOk) {
				y += 18.f * (1.f + (line.open ? (float) line.steps.size() : 0.f));
				continue;
			}
			y = paintChain(vg, line, i, 8.f, y, width, paint);
			y += 6.f;
		}
		if (vg)
			nvgRestore(vg);
		return y + 4.f;
	}

	void step() override {
		Widget::step();
		if (revision && seenRevision != *revision) {
			seenRevision = *revision;
			forcePin = true;
		}
		float viewW = 80.f;
		float viewH = 40.f;
		if (parent && parent->parent) {
			viewW = parent->parent->box.size.x;
			viewH = parent->parent->box.size.y;
		}
		box.pos = Vec();
		box.size.x = std::max(40.f, viewW - 12.f);
		float contentH = 28.f;
		if (APP->window && APP->window->vg)
			contentH = layoutContent(APP->window->vg, false);
		box.size.y = std::max(contentH, viewH);
	}

	void draw(const DrawArgs& args) override {
		layoutContent(args.vg, true);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		for (const ChainHit& hit : hits) {
			if (!hit.box.contains(e.pos))
				continue;
			if (onToggle)
				onToggle(hit.line, hit.step);
			e.consume(this);
			return;
		}
	}
};


struct Conversation : ui::ScrollWidget {
	Transcript* transcript = NULL;

	Conversation() {
		transcript = new Transcript;
		container->addChild(transcript);
	}

	void step() override {
		ScrollWidget::step();
		if (transcript && transcript->forcePin) {
			math::Rect bound = getContainerOffsetBound();
			offset.y = bound.pos.y + std::max(0.f, bound.size.y);
			container->box.pos = offset.neg().round();
			transcript->forcePin = false;
		}
	}
};


struct PromptField : ui::TextField {
	std::function<void()> onSubmit;
	std::function<void(const std::string&)> onEdit;

	void onAction(const ActionEvent& e) override {
		if (onSubmit)
			onSubmit();
	}

	void onChange(const ChangeEvent& e) override {
		if (onEdit)
			onEdit(text);
	}

	float textWidthAt(NVGcontext* vg, int index) {
		if (index <= 0 || text.empty())
			return 0.f;
		index = std::min(index, (int) text.size());
		float bounds[4];
		nvgTextBounds(vg, 0.f, 0.f, text.c_str(), text.c_str() + index, bounds);
		return bounds[2] - bounds[0];
	}

	void draw(const DrawArgs& args) override {
		if (!prepareNotes(args.vg))
			return;
		nvgSave(args.vg);
		nvgScissor(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		std::string shown = text.empty() ? placeholder : text;
		float bounds[4];
		nvgTextBounds(args.vg, 0.f, 0.f, shown.c_str(), NULL, bounds);
		float textW = bounds[2] - bounds[0];
		float avail = std::max(1.f, box.size.x);
		float x = 0.f;
		if (!text.empty() && textW > avail)
			x = avail - textW;
		NVGcolor color = NOTES_FG;
		if (text.empty())
			color.a = 0.45f;
		nvgFillColor(args.vg, color);
		nvgText(args.vg, x, box.size.y * 0.5f, shown.c_str(), NULL);
		if (this == APP->event->selectedWidget && !text.empty()) {
			int begin = std::min(cursor, selection);
			int end = std::max(cursor, selection);
			if (begin != end) {
				float x0 = x + textWidthAt(args.vg, begin);
				float x1 = x + textWidthAt(args.vg, end);
				nvgBeginPath(args.vg);
				nvgRect(args.vg, x0, 3.f, std::max(1.f, x1 - x0), box.size.y - 6.f);
				NVGcolor fill = NOTES_FG;
				fill.a = 0.25f;
				nvgFillColor(args.vg, fill);
				nvgFill(args.vg);
				nvgFillColor(args.vg, NOTES_FG);
				nvgText(args.vg, x, box.size.y * 0.5f, text.c_str(), NULL);
			}
			float caret = x + textWidthAt(args.vg, cursor);
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, caret, 4.f);
			nvgLineTo(args.vg, caret, box.size.y - 4.f);
			nvgStrokeColor(args.vg, NOTES_FG);
			nvgStrokeWidth(args.vg, 1.f);
			nvgStroke(args.vg);
		}
		nvgRestore(args.vg);
	}

	int getTextPosition(Vec mousePos) override {
		if (!APP->window || !APP->window->vg || text.empty())
			return 0;
		NVGcontext* vg = APP->window->vg;
		nvgSave(vg);
		if (!prepareNotes(vg)) {
			nvgRestore(vg);
			return 0;
		}
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		float bounds[4];
		nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, bounds);
		float textW = bounds[2] - bounds[0];
		float avail = std::max(1.f, box.size.x);
		float origin = (!text.empty() && textW > avail) ? avail - textW : 0.f;
		float target = mousePos.x - origin;
		int best = 0;
		float bestDist = 1e9f;
		size_t i = 0;
		while (true) {
			float width = textWidthAt(vg, (int) i);
			float dist = std::fabs(width - target);
			if (dist < bestDist) {
				bestDist = dist;
				best = (int) i;
			}
			if (i >= text.size())
				break;
			i++;
			while (i < text.size() && ((unsigned char) text[i] & 0xC0) == 0x80)
				i++;
		}
		nvgRestore(vg);
		return best;
	}
};


struct SendButton : widget::OpaqueWidget {
	std::function<void()> action;
	bool enabled = true;

	void draw(const DrawArgs& args) override {
		nvgSave(args.vg);
		if (!prepareNotes(args.vg)) {
			nvgRestore(args.vg);
			return;
		}
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		NVGcolor color = NOTES_FG;
		if (!enabled)
			color.a = 0.4f;
		nvgFillColor(args.vg, color);
		nvgText(args.vg, box.size.x * 0.5f, box.size.y * 0.5f, "Send", NULL);
		nvgRestore(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
			if (enabled && action)
				action();
		}
	}
};


struct EngineerFace : widget::Widget {
	bool floating = false;
	bool live = true;
	std::vector<ChatLine>* lines = NULL;
	int* revision = NULL;
	std::string* promptText = NULL;
	bool* permuteMode = NULL;
	bool* busy = NULL;
	bool* apiOk = NULL;
	std::string* contextLine = NULL;
	std::function<void()> onSend;
	std::function<void(bool)> onMode;
	std::function<void()> onExpand;
	std::function<void(int, int)> onToggle;
	Conversation* conversation = NULL;
	Transcript* transcript = NULL;
	PromptField* prompt = NULL;
	SendButton* sendButton = NULL;
	math::Rect analyzeBox;
	math::Rect permuteBox;
	math::Rect expandBox;
	bool showContext = false;

	EngineerFace() {
		conversation = new Conversation;
		transcript = conversation->transcript;
		addChild(conversation);

		prompt = new PromptField;
		prompt->placeholder = "Type a request.";
		prompt->onSubmit = [this]() {
			if (live && onSend)
				onSend();
		};
		prompt->onEdit = [this](const std::string& value) {
			if (live && promptText)
				*promptText = value;
		};
		addChild(prompt);

		sendButton = new SendButton;
		sendButton->action = [this]() {
			if (live && onSend)
				onSend();
		};
		addChild(sendButton);
	}

	void detach() {
		live = false;
		lines = NULL;
		revision = NULL;
		promptText = NULL;
		permuteMode = NULL;
		busy = NULL;
		apiOk = NULL;
		contextLine = NULL;
	}

	void layoutHeader(NVGcontext* vg) {
		float w = box.size.x;
		bool fontOk = false;
		if (vg) {
			nvgSave(vg);
			fontOk = prepareNotes(vg);
		}
		auto widthOf = [&](const char* text) {
			if (fontOk)
				return notesTextWidth(vg, text);
			return 7.2f * (float) std::strlen(text);
		};
		const char* expandLabel = floating ? "Close" : "Expand";
		float right = w - 22.f;
		float expandW = widthOf(expandLabel);
		expandBox = math::Rect(math::Vec(right - expandW, 0.f), math::Vec(expandW + 2.f, HEADER_H));
		right -= expandW + 14.f;
		float permuteW = widthOf("Permute");
		permuteBox = math::Rect(math::Vec(right - permuteW, 0.f), math::Vec(permuteW + 2.f, HEADER_H));
		right -= permuteW + 12.f;
		float analyzeW = widthOf("Analyze");
		analyzeBox = math::Rect(math::Vec(right - analyzeW, 0.f), math::Vec(analyzeW + 2.f, HEADER_H));
		float titleW = widthOf("Studio Engineer");
		showContext = false;
		if (contextLine && !contextLine->empty()) {
			float contextW = fontOk ? notesTextWidth(vg, contextLine->c_str()) : 7.2f * (float) contextLine->size();
			if (8.f + titleW + 12.f + contextW < analyzeBox.pos.x - 8.f)
				showContext = true;
		}
		if (vg)
			nvgRestore(vg);
	}

	void step() override {
		if (!live)
			return;
		if (prompt && promptText && APP->event && prompt != APP->event->selectedWidget && prompt->text != *promptText)
			prompt->setText(*promptText);
		if (sendButton)
			sendButton->enabled = !busy || !*busy;
		if (transcript) {
			transcript->lines = lines;
			transcript->revision = revision;
			transcript->onToggle = onToggle;
		}
		float w = std::max(40.f, box.size.x);
		float h = std::max(HEADER_H + PROMPT_H + 20.f, box.size.y);
		if (conversation) {
			conversation->box.pos = Vec(0.f, HEADER_H);
			conversation->box.size = Vec(w, std::max(20.f, h - HEADER_H - PROMPT_H));
		}
		if (sendButton) {
			sendButton->box.pos = Vec(w - 56.f, h - PROMPT_H);
			sendButton->box.size = Vec(56.f, PROMPT_H);
		}
		if (prompt) {
			prompt->box.pos = Vec(8.f, h - PROMPT_H + 4.f);
			prompt->box.size = Vec(std::max(20.f, w - 72.f), PROMPT_H - 8.f);
		}
		layoutHeader(APP->window ? APP->window->vg : NULL);
		Widget::step();
	}

	void drawHeader(NVGcontext* vg) {
		if (!prepareNotes(vg))
			return;
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		float cy = HEADER_H * 0.5f;
		nvgFillColor(vg, NOTES_FG);
		nvgText(vg, 8.f, cy, "Studio Engineer", NULL);
		if (showContext && contextLine) {
			float titleW = notesTextWidth(vg, "Studio Engineer");
			nvgText(vg, 8.f + titleW + 12.f, cy, contextLine->c_str(), NULL);
		}
		auto modeText = [&](const char* label, math::Rect box, bool active) {
			NVGcolor color = NOTES_FG;
			if (!active)
				color.a = 0.4f;
			nvgFillColor(vg, color);
			nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			nvgText(vg, box.pos.x, cy, label, NULL);
			if (active) {
				nvgBeginPath(vg);
				nvgMoveTo(vg, box.pos.x, HEADER_H - 3.f);
				nvgLineTo(vg, box.pos.x + box.size.x - 2.f, HEADER_H - 3.f);
				nvgStrokeColor(vg, NOTES_FG);
				nvgStrokeWidth(vg, 1.f);
				nvgStroke(vg);
			}
		};
		bool permute = permuteMode && *permuteMode;
		modeText("Analyze", analyzeBox, !permute);
		modeText("Permute", permuteBox, permute);
		modeText(floating ? "Close" : "Expand", expandBox, false);
		float markX = box.size.x - 12.f;
		bool ok = apiOk && *apiOk;
		nvgBeginPath(vg);
		nvgCircle(vg, markX, cy, 3.2f);
		if (ok) {
			nvgFillColor(vg, NOTES_FG);
			nvgFill(vg);
		}
		else {
			nvgStrokeColor(vg, NOTES_FG);
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}
		NVGcolor rule = NOTES_FG;
		rule.a = 0.25f;
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, HEADER_H - 0.5f);
		nvgLineTo(vg, box.size.x, HEADER_H - 0.5f);
		nvgMoveTo(vg, 0.f, box.size.y - PROMPT_H + 0.5f);
		nvgLineTo(vg, box.size.x, box.size.y - PROMPT_H + 0.5f);
		nvgStrokeColor(vg, rule);
		nvgStrokeWidth(vg, 1.f);
		nvgStroke(vg);
	}

	void draw(const DrawArgs& args) override {
		nvgSave(args.vg);
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, NOTES_BG);
		nvgFill(args.vg);
		if (live)
			drawHeader(args.vg);
		Widget::draw(args);
		nvgRestore(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (!live) {
			Widget::onButton(e);
			return;
		}
		Widget::onButton(e);
		if (!e.isPropagating() || e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (analyzeBox.contains(e.pos)) {
			if (onMode)
				onMode(false);
			e.consume(this);
		}
		else if (permuteBox.contains(e.pos)) {
			if (onMode)
				onMode(true);
			e.consume(this);
		}
		else if (expandBox.contains(e.pos)) {
			if (onExpand)
				onExpand();
			e.consume(this);
		}
	}
};


struct EngineerPanel : widget::OpaqueWidget {
	EngineerFace* face = NULL;

	EngineerPanel() {
		face = new EngineerFace;
		face->floating = true;
		addChild(face);
	}

	void step() override {
		if (face) {
			face->box.pos = Vec(1.f, 1.f);
			face->box.size = Vec(std::max(0.f, box.size.x - 2.f), std::max(0.f, box.size.y - 2.f));
		}
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, NOTES_BG);
		nvgFill(args.vg);
		nvgStrokeColor(args.vg, NOTES_FG);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStroke(args.vg);
		Widget::draw(args);
	}
};


static std::vector<std::string> inspectedNames(const std::vector<int64_t>& ids) {
	std::vector<std::string> names;
	if (!APP->engine || !APP->scene || !APP->scene->rack)
		return names;
	bool whole = true;
	for (int64_t id : ids) {
		if (APP->engine->getModule(id)) {
			whole = false;
			break;
		}
	}
	if (whole) {
		for (ModuleWidget* widget : APP->scene->rack->getModules()) {
			engine::Module* module = widget ? widget->getModule() : NULL;
			if (module)
				names.push_back(moduleLabel(module));
		}
	}
	else {
		for (int64_t id : ids) {
			engine::Module* module = APP->engine->getModule(id);
			if (module)
				names.push_back(moduleLabel(module));
		}
	}
	return names;
}


static std::string clipDetail(const std::string& text) {
	std::string detail = redactKey(text);
	if (detail.size() > 6000) {
		detail.resize(6000);
		detail += "\nThe text is truncated.";
	}
	return detail;
}


struct StudioEngineer : engine::Module {
	StudioEngineer() {
		config(0, 0, 0, 0);
	}
};


struct StudioEngineerWidget : ModuleWidget {
	EngineerFace* face = NULL;
	WeakPtr<EngineerPanel> panel;
	std::shared_ptr<Job> job;
	std::vector<ChatLine> lines;
	std::string promptText;
	std::string contextLine = "Context: the whole patch.";
	std::string previousChange;
	int contentRevision = 0;
	int variation = 1;
	bool permuteMode = false;
	bool busy = false;
	bool apiOk = false;

	explicit StudioEngineerWidget(StudioEngineer* module) {
		setModule(module);
		box.size = Vec(PANEL_W, RACK_GRID_HEIGHT);
		job = std::make_shared<Job>();
		face = new EngineerFace;
		addChild(face);
		bindFace(face);
	}

	~StudioEngineerWidget() {
		EngineerPanel* live = panel;
		if (!live)
			return;
		if (live->face)
			live->face->detach();
		live->requestDelete();
		panel.set(NULL);
	}

	void bindFace(EngineerFace* view) {
		if (!view)
			return;
		view->lines = &lines;
		view->revision = &contentRevision;
		view->promptText = &promptText;
		view->permuteMode = &permuteMode;
		view->busy = &busy;
		view->apiOk = &apiOk;
		view->contextLine = &contextLine;
		view->onSend = [this, view]() {
			if (view->prompt)
				promptText = view->prompt->text;
			send();
		};
		view->onMode = [this](bool permute) {
			permuteMode = permute;
		};
		view->onExpand = [this]() {
			togglePanel();
		};
		view->onToggle = [this](int line, int step) {
			toggleStep(line, step);
		};
	}

	void clearPrompts() {
		promptText.clear();
		if (face && face->prompt)
			face->prompt->setText("");
		EngineerPanel* live = panel;
		if (live && live->face && live->face->prompt)
			live->face->prompt->setText("");
	}

	void openPanel() {
		if (panel || !APP->scene)
			return;
		EngineerPanel* live = new EngineerPanel;
		bindFace(live->face);
		math::Vec win = APP->scene->box.size;
		float w = std::min(760.f, std::max(480.f, win.x - 48.f));
		float h = std::min(640.f, std::max(360.f, win.y - 80.f));
		live->box.size = Vec(w, h);
		live->box.pos = Vec(std::max(8.f, (win.x - w) * 0.5f), std::max(36.f, (win.y - h) * 0.5f));
		APP->scene->addChild(live);
		panel.set(live);
	}

	void closePanel() {
		EngineerPanel* live = panel;
		if (!live)
			return;
		if (live->face)
			live->face->detach();
		live->requestDelete();
		panel.set(NULL);
	}

	void togglePanel() {
		if (panel)
			closePanel();
		else
			openPanel();
	}

	void toggleStep(int line, int step) {
		if (line < 0 || line >= (int) lines.size() || !lines[line].chain)
			return;
		if (step < 0)
			lines[line].open = !lines[line].open;
		else if (step < (int) lines[line].steps.size())
			lines[line].steps[step].open = !lines[line].steps[step].open;
	}

	bool onRack() {
		StudioEngineer* engineer = dynamic_cast<StudioEngineer*>(module);
		if (!engineer || !APP->scene || !APP->scene->rack)
			return false;
		return APP->scene->rack->getModule(engineer->id) == this;
	}

	void pushLine(ChatLine line) {
		lines.push_back(line);
		if (lines.size() > 40)
			lines.erase(lines.begin());
		contentRevision++;
	}

	int lastChainIndex() {
		if (lines.empty() || !lines.back().chain)
			return -1;
		return (int) lines.size() - 1;
	}

	void beginChain(const std::vector<int64_t>& ids) {
		ChatLine line;
		line.chain = true;
		line.open = true;
		line.summary = "The request is in progress.";
		line.summaryState = STEP_RUN;
		ChainStep readStep;
		readStep.state = STEP_OK;
		readStep.title = "Rack read the context.";
		readStep.detail = contextSentence(ids);
		readStep.open = true;
		ChainStep sendStep;
		sendStep.state = STEP_RUN;
		sendStep.title = "Rack sends the request.";
		ChainStep planStep;
		planStep.state = STEP_WAIT;
		planStep.title = "Rack receives the plan.";
		line.steps.push_back(readStep);
		line.steps.push_back(sendStep);
		line.steps.push_back(planStep);
		pushLine(line);
	}

	void markSent(ChatLine& line) {
		if (line.steps.size() < 2)
			return;
		line.steps[1].state = STEP_OK;
		line.steps[1].title = "Rack sent the request.";
	}

	void failChain(const std::string& detail, bool sent) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		if (!sent && line.steps.size() >= 2) {
			line.steps[1].state = STEP_FAIL;
			line.steps[1].title = "The request failed.";
			line.steps[1].detail = detail;
			line.steps[1].open = true;
			if (line.steps.size() > 2)
				line.steps.resize(2);
		}
		else {
			markSent(line);
			if (line.steps.size() >= 3) {
				line.steps[2].state = STEP_FAIL;
				line.steps[2].title = "The request failed.";
				line.steps[2].detail = detail;
				line.steps[2].open = true;
			}
		}
		line.summary = "The request failed.";
		line.summaryState = STEP_FAIL;
		line.open = true;
		contentRevision++;
	}

	void finishAnalyze(const std::string& text, const std::vector<int64_t>& ids) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markSent(line);
		if (line.steps.size() >= 3) {
			line.steps[2].state = STEP_OK;
			line.steps[2].title = "Rack received the plan.";
			line.steps[2].detail = clipDetail(text);
			line.steps[2].open = true;
		}
		std::vector<std::string> names = inspectedNames(ids);
		if (names.empty()) {
			ChainStep step;
			step.state = STEP_OK;
			step.title = "The rack has no modules.";
			line.steps.push_back(step);
		}
		else {
			int shown = std::min(12, (int) names.size());
			for (int i = 0; i < shown; i++) {
				ChainStep step;
				step.state = STEP_OK;
				step.title = "Rack inspected " + names[i] + ".";
				line.steps.push_back(step);
			}
			if ((int) names.size() > shown) {
				ChainStep step;
				step.state = STEP_OK;
				step.title = string::f("Rack inspected %d more modules.", (int) names.size() - shown);
				line.steps.push_back(step);
			}
		}
		line.summary = "Rack completed the analysis.";
		line.summaryState = STEP_OK;
		line.open = true;
		contentRevision++;
	}

	void finishPermute(const EditResult& edit) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markSent(line);
		if (line.steps.size() >= 3) {
			line.steps[2].state = STEP_OK;
			line.steps[2].title = "Rack received the plan.";
			line.steps[2].detail = clipDetail(edit.explanation);
			line.steps[2].open = !edit.explanation.empty();
		}
		bool anyFail = false;
		for (const ChainStep& step : edit.steps) {
			line.steps.push_back(step);
			if (step.state == STEP_FAIL)
				anyFail = true;
		}
		if (edit.steps.empty()) {
			ChainStep step;
			step.state = STEP_FAIL;
			step.title = "The response is not valid.";
			step.detail = clipDetail(edit.text);
			step.open = true;
			line.steps.push_back(step);
			line.summary = "The request failed.";
			line.summaryState = STEP_FAIL;
		}
		else if (anyFail && !edit.changed) {
			line.summary = "The request failed.";
			line.summaryState = STEP_FAIL;
		}
		else if (edit.changed) {
			line.summary = "Rack changed the patch.";
			line.summaryState = STEP_OK;
		}
		else {
			line.summary = "The patch is the same.";
			line.summaryState = STEP_OK;
		}
		line.open = true;
		contentRevision++;
	}

	void send() {
		if (busy || !onRack())
			return;
		std::string request = string::trim(promptText);
		bool permute = permuteMode;

		std::string url = string::trim(settings::llmApiUrl);
		std::string modelName = string::trim(settings::llmModel);
		if (url.empty())
			url = DEFAULT_API_URL;
		if (modelName.empty())
			modelName = DEFAULT_MODEL;
		std::string key = keyFromSettings();

		int thisVariation = 0;
		std::string userLine;
		if (permute) {
			thisVariation = variation;
			if (request.empty())
				userLine = string::f("Permute the patch. Variation %d.", thisVariation);
			else
				userLine = request;
		}
		else {
			userLine = request.empty() ? "Analyze the patch." : request;
		}

		ChatLine user;
		user.user = true;
		user.text = userLine;
		pushLine(user);
		std::vector<int64_t> contextIds = getAnalysisContext();
		beginChain(contextIds);

		if (key.empty() && !allowsEmptyKey(url)) {
			failChain("The API key is empty. The Help menu has the key field.", false);
			return;
		}
		if (permute)
			variation++;
		clearPrompts();

		std::string snapshot = describeSnapshot(contextIds);
		std::string userPrompt = snapshot;
		if (!request.empty())
			userPrompt = "User request: " + request + "\n\n" + userPrompt;
		else
			userPrompt = "User request: none.\n\n" + userPrompt;
		if (permute) {
			std::string previous = previousChange.empty() ? "There is no previous change." : previousChange;
			userPrompt = string::f("Variation: %d\nFocus: %s\nPrevious change: %s\n", thisVariation, variationFocus(thisVariation), previous.c_str()) + userPrompt;
		}

		std::string systemPrompt;
		if (permute) {
			systemPrompt =
				"You edit a VCV Rack patch. "
				"Return one JSON object and no other text. "
				"The JSON object has the keys explanation and actions. "
				"explanation is plain text in short sentences. "
				"Do not use contractions. Do not use -ing verb forms. "
				"Use only these modals: can, will, must. "
				"actions is an array of at most 8 objects. "
				"Each object has the key op. "
				"op setParam requires moduleId, param, and value. value is the display value. "
				"op addCable requires outputModuleId, output, inputModuleId, and input. "
				"op removeCable requires outputModuleId, output, inputModuleId, and input. "
				"op addModule requires plugin and slug. Prefer Fundamental or Core. "
				"Use moduleId \"new\" for the module added earlier in this array. "
				"You must change the patch. Do not repeat the previous change. "
				"If the user request is present, follow that request. "
				"Use only ids, parameter names, and port names from the snapshot. "
				"Do not invent modules or ports. "
				"Example: {\"explanation\":\"The VCO frequency is 220 Hz.\",\"actions\":[{\"op\":\"setParam\",\"moduleId\":12,\"param\":\"Frequency\",\"value\":220}]}";
		}
		else {
			systemPrompt =
				"You explain a VCV Rack Eurorack patch. "
				"The user message is a snapshot of the rack. "
				"Explain the signal from the sources to the audio output. "
				"Use short sentences. Do not use contractions. Do not use -ing verb forms. "
				"Use only these modals: can, will, must. "
				"Do not invent modules, cables, or values. "
				"Name each module that you mention. "
				"Voltages are one moment in time. "
				"Do not include a Mermaid diagram. "
				"If the user request is present, answer that request. "
				"If the rack has no modules, say that.";
		}

		{
			std::lock_guard<std::mutex> lock(job->mutex);
			job->busy = true;
			job->ready = false;
			job->ok = false;
			job->permute = permute;
			job->text.clear();
		}
		busy = true;
		std::shared_ptr<Job> jobRef = job;
		std::thread([jobRef, url, key, modelName, systemPrompt, userPrompt, permute]() {
			requestModel(jobRef, url, key, modelName, systemPrompt, userPrompt, permute);
		}).detach();
	}

	void pollJob() {
		std::string text;
		bool ready = false;
		bool ok = false;
		bool permute = false;
		{
			std::lock_guard<std::mutex> lock(job->mutex);
			busy = job->busy;
			if (!job->ready)
				return;
			ready = true;
			ok = job->ok;
			permute = job->permute;
			text = job->text;
			job->ready = false;
		}
		if (!ready)
			return;
		text = redactKey(text);
		if (!ok) {
			failChain(text.empty() ? "The request failed." : text, true);
			return;
		}
		if (!permute) {
			finishAnalyze(text, getAnalysisContext());
			return;
		}
		if (!onRack()) {
			failChain("The module is not on the rack.", true);
			return;
		}
		EditResult edit = applyPermutation(text, getAnalysisContext());
		if (!edit.summary.empty())
			previousChange = edit.summary;
		finishPermute(edit);
	}

	void step() override {
		contextLine = contextSentence(getAnalysisContext());
		apiOk = apiSettingsValid();
		if (job) {
			std::lock_guard<std::mutex> lock(job->mutex);
			busy = job->busy;
		}
		pollJob();
		if (face) {
			face->box.pos = Vec();
			face->box.size = box.size;
		}
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, NOTES_BG);
		nvgFill(args.vg);
		ModuleWidget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			Widget::onButton(e);
			if (e.isConsumed())
				return;
		}
		ModuleWidget::onButton(e);
	}
};


Model* modelStudioEngineer = createModel<StudioEngineer, StudioEngineerWidget>("StudioEngineer");
