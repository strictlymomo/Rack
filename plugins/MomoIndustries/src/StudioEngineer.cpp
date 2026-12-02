#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include <rack.hpp>


using namespace rack;


static const float PANEL_W = 36.f * RACK_GRID_WIDTH;
// Browser preview and screenshots have no module, so they keep this height.
static const int PANEL_ROWS = 3;
static const float ROW_DRAG_H = 8.f;
static const float ICON_HIT = 24.f;
static const int MAX_ACTIONS_PER_ROUND = 16;
static const int MAX_TOTAL_ACTIONS = 36;
static const int MAX_PERMUTE_ROUNDS = 5;
static const size_t MAX_SNAPSHOT_CHARS = 45000;
static const char* DEFAULT_API_URL = "https://api.openai.com/v1/chat/completions";
static const char* DEFAULT_MODEL = "gpt-4o-mini";


// Share Tech Mono, 12 px. One size for the chain hierarchy.
// Title is near white. Detail is mid gray. Secondary text is dimmer gray.
static const float NOTES_FONT_SIZE = 12.f;
static const NVGcolor TEXT_TITLE = nvgRGB(0xf4, 0xf4, 0xf5);
static const NVGcolor TEXT_DETAIL = nvgRGB(0xa1, 0xa1, 0xaa);
static const NVGcolor TEXT_MUTED = nvgRGB(0x71, 0x71, 0x7a);
static const NVGcolor TEXT_FAIL = nvgRGB(0xc4, 0x7a, 0x7a);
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
	// Optional unclipped detail included when the user copies the transcript.
	std::string fullDetail;
	bool open = false;
};


struct ChatLine {
	bool user = false;
	std::string text;
	std::string mode;
	std::string context;
	bool chain = false;
	bool open = true;
	std::string summary;
	StepState summaryState = STEP_RUN;
	std::vector<ChainStep> steps;
	std::string finalOutput;
};


struct ChatMessage {
	std::string role;
	std::string content;
};


struct Job {
	std::mutex mutex;
	std::condition_variable cv;
	bool busy = false;
	bool cancelled = false;
	bool permute = false;

	// Analyze completion state.
	bool analyzeReady = false;
	bool analyzeOk = false;
	std::string analyzeText;

	// Permute multi-round handshake between worker thread and UI thread.
	int activeRoundSending = 0;
	int seenRoundSending = 0;
	bool hasPendingRound = false;
	bool roundExecuted = false;
	int pendingRoundNumber = 0;
	std::string pendingRoundText;
	bool continueNextRound = false;
	std::string nextUserFeedback;
	bool permuteFinished = false;
	bool permuteFailed = false;
	std::string permuteError;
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
	if (portId >= 0 && portId < (int) infos.size() && infos[portId])
		return infos[portId]->getName();
	return string::f("id %d", portId);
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


static void collectPlugins(std::vector<plugin::Plugin*>& plugins);


static std::string quoteName(std::string name) {
	std::string out;
	out.reserve(name.size());
	for (char c : name) {
		if (c == '"' || c == '\n' || c == '\r')
			out.push_back(' ');
		else
			out.push_back(c);
	}
	return out;
}


static float paramDisplayFor(engine::ParamQuantity* pq, float v) {
	if (!pq)
		return v;
	float x = v;
	if (pq->displayBase == 0.f) {
		x = v;
	}
	else if (pq->displayBase < 0.f) {
		if (v <= 0.f)
			return NAN;
		x = std::log(v) / std::log(-pq->displayBase);
	}
	else {
		x = std::pow(pq->displayBase, v);
	}
	return x * pq->displayMultiplier + pq->displayOffset;
}


static std::string paramRangeText(engine::ParamQuantity* pq) {
	if (!pq)
		return "";
	if (engine::SwitchQuantity* sq = dynamic_cast<engine::SwitchQuantity*>(pq)) {
		if (!sq->labels.empty()) {
			std::string out = " [options:";
			int shown = std::min((int) sq->labels.size(), 12);
			for (int i = 0; i < shown; i++) {
				if (i)
					out += ",";
				out += " \"" + quoteName(sq->labels[i]) + "\"";
			}
			if ((int) sq->labels.size() > shown)
				out += ", ...";
			out += "]";
			return out;
		}
	}
	float minD = paramDisplayFor(pq, pq->getMinValue());
	float maxD = paramDisplayFor(pq, pq->getMaxValue());
	if (!std::isfinite(minD) || !std::isfinite(maxD))
		return "";
	if (minD > maxD)
		std::swap(minD, maxD);
	return string::f(" [%.4g..%.4g%s]", minD, maxD, pq->getUnit().c_str());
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
		text += string::f("\nModule id %lld.\n", (long long) module->id);
		text += "Name: " + moduleTitle(module) + ".\n";
		if (module->model->plugin)
			text += string::f("Plugin %s, slug %s.\n", module->model->plugin->slug.c_str(), module->model->slug.c_str());
		text += string::f("Row %d, %d HP from the left.\n", row + 1, hp);
		if (inContext)
			text += "This module is in the context.\n";
		else
			text += "This module is outside the context.\n";
		text += module->isBypassed() ? "Bypass: on.\n" : "Bypass: off.\n";

		text += "Output ports. Copy the id or the name.\n";
		if (module->outputInfos.empty()) {
			text += "None.\n";
		}
		else {
			for (int i = 0; i < (int) module->outputInfos.size(); i++)
				text += string::f("id %d \"%s\"\n", i, quoteName(portName(module, false, i)).c_str());
		}
		text += "Input ports. Copy the id or the name.\n";
		if (module->inputInfos.empty()) {
			text += "None.\n";
		}
		else {
			for (int i = 0; i < (int) module->inputInfos.size(); i++)
				text += string::f("id %d \"%s\"\n", i, quoteName(portName(module, true, i)).c_str());
		}

		text += "Parameters. Copy the id or the label.\n";
		std::vector<engine::ParamQuantity*> params;
		for (engine::ParamQuantity* pq : module->paramQuantities) {
			if (pq)
				params.push_back(pq);
		}
		std::stable_sort(params.begin(), params.end(), [](engine::ParamQuantity* a, engine::ParamQuantity* b) {
			float aRange = std::fabs(a->getMaxValue() - a->getMinValue());
			float bRange = std::fabs(b->getMaxValue() - b->getMinValue());
			bool aDiff = std::fabs(a->getValue() - a->getDefaultValue()) > std::max(1e-5f, aRange * 1e-5f);
			bool bDiff = std::fabs(b->getValue() - b->getDefaultValue()) > std::max(1e-5f, bRange * 1e-5f);
			return aDiff && !bDiff;
		});
		if (params.empty()) {
			text += "None.\n";
		}
		else {
			int listed = 0;
			for (engine::ParamQuantity* pq : params) {
				if (listed >= 48) {
					text += "The parameter list is truncated.\n";
					break;
				}
				std::string label = pq->getLabel();
				if (label.empty())
					label = string::f("#%d", pq->paramId + 1);
				text += string::f("id %d \"%s\" %s%s%s\n",
					pq->paramId,
					quoteName(label).c_str(),
					pq->getDisplayValueString().c_str(),
					pq->getUnit().c_str(),
					paramRangeText(pq).c_str());
				listed++;
			}
		}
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
			text += string::f("Cable id %lld: module id %lld %s port id %d \"%s\" output -> module id %lld %s port id %d \"%s\" input, %s\n",
				(long long) cable->id,
				(long long) cable->outputModule->id,
				moduleTitle(cable->outputModule).c_str(),
				cable->outputId,
				portName(cable->outputModule, false, cable->outputId).c_str(),
				(long long) cable->inputModule->id,
				moduleTitle(cable->inputModule).c_str(),
				cable->inputId,
				portName(cable->inputModule, true, cable->inputId).c_str(),
				voltage.c_str());
			shown++;
		}
	}

	text += "\n" + signalMermaid(contextIds, std::vector<int64_t>()) + "\n";

	std::string catalog = "\nInstalled modules you can add (plugin -> slug: name):\n";
	std::vector<plugin::Plugin*> plugins;
	collectPlugins(plugins);
	bool catalogFull = false;
	for (plugin::Plugin* plugin : plugins) {
		if (!plugin || catalogFull)
			break;
		std::string line = plugin->slug + ": ";
		int count = 0;
		for (plugin::Model* model : plugin->models) {
			if (!model || model->hidden)
				continue;
			std::string item = string::f("%s\"%s\" (%s)", count ? ", " : "", quoteName(model->name).c_str(), model->slug.c_str());
			if (text.size() + catalog.size() + line.size() + item.size() + 4 > MAX_SNAPSHOT_CHARS) {
				if (count)
					catalog += line + "\n";
				catalog += "The module list is truncated.\n";
				catalogFull = true;
				break;
			}
			line += item;
			count++;
		}
		if (!catalogFull && count > 0)
			catalog += line + "\n";
	}
	text += catalog;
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


static std::string chatRequestBody(const std::string& model, const std::vector<ChatMessage>& messages, bool permute, bool completionTokens, bool includeTemperature, bool lowReasoning) {
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "model", json_string(model.c_str()));
	if (includeTemperature)
		json_object_set_new(rootJ, "temperature", json_real(permute ? 0.85 : 0.2));
	if (lowReasoning)
		json_object_set_new(rootJ, "reasoning_effort", json_string("low"));
	const char* limitField = completionTokens ? "max_completion_tokens" : "max_tokens";
	int limit = completionTokens ? COMPLETION_TOKEN_BUDGET : (permute ? 3200 : 1400);
	json_object_set_new(rootJ, limitField, json_integer(limit));

	json_t* messagesJ = json_array();
	for (const ChatMessage& msg : messages) {
		json_t* msgJ = json_object();
		json_object_set_new(msgJ, "role", json_string(msg.role.c_str()));
		json_object_set_new(msgJ, "content", json_stringn(msg.content.c_str(), msg.content.size()));
		json_array_append_new(messagesJ, msgJ);
	}
	json_object_set_new(rootJ, "messages", messagesJ);

	char* reqStr = json_dumps(rootJ, JSON_COMPACT);
	json_decref(rootJ);
	if (!reqStr)
		return "";
	std::string body = reqStr;
	std::free(reqStr);
	return body;
}


struct ModelCallResult {
	bool ok = false;
	std::string text;
};


static ModelCallResult parseHttpModelResponse(long httpStatus, const std::string& error, const std::string& response) {
	ModelCallResult out;
	if (!error.empty()) {
		out.text = "The request failed. " + error;
		return out;
	}

	json_error_t jsonError;
	json_t* responseJ = json_loads(response.c_str(), 0, &jsonError);
	if (!responseJ) {
		out.text = "The response is not valid.";
		return out;
	}
	DEFER({json_decref(responseJ);});

	json_t* errorJ = json_object_get(responseJ, "error");
	if (json_is_object(errorJ)) {
		json_t* messageJ = json_object_get(errorJ, "message");
		out.text = "The request failed.";
		if (json_is_string(messageJ))
			out.text += " " + std::string(json_string_value(messageJ));
		return out;
	}
	if (httpStatus >= 400) {
		out.text = string::f("The request failed. HTTP %ld.", httpStatus);
		return out;
	}

	std::string content = responseVisibleText(responseJ);
	if (content.empty()) {
		out.text = noTextMessage(responseJ);
		return out;
	}
	out.ok = true;
	out.text = content;
	return out;
}


static ModelCallResult callModelOnce(
	const std::string& url,
	const std::string& key,
	const std::string& model,
	const std::vector<ChatMessage>& messages,
	bool permute,
	bool& completionTokens,
	bool& includeTemperature,
	bool& lowReasoning) {
	ModelCallResult fail;
	try {
		for (int attempt = 0; attempt < 3; attempt++) {
			std::string body = chatRequestBody(model, messages, permute, completionTokens, includeTemperature, lowReasoning);
			if (body.empty()) {
				fail.text = "The request failed.";
				return fail;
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
			return parseHttpModelResponse(httpStatus, error, response);
		}
	}
	catch (const std::exception&) {
		fail.text = "The request failed.";
		return fail;
	}
	catch (...) {
		fail.text = "The request failed.";
		return fail;
	}
	fail.text = "The request failed.";
	return fail;
}


static void runAnalyzeWorker(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt) {
	bool completionTokens = modelUsesCompletionTokenLimit(model);
	bool includeTemperature = !modelOmitsTemperature(model);
	bool lowReasoning = completionTokens;
	std::vector<ChatMessage> messages = {
		{"system", systemPrompt},
		{"user", userPrompt}
	};
	ModelCallResult res = callModelOnce(url, key, model, messages, false, completionTokens, includeTemperature, lowReasoning);
	std::lock_guard<std::mutex> lock(job->mutex);
	job->busy = false;
	if (job->cancelled)
		return;
	job->analyzeReady = true;
	job->analyzeOk = res.ok;
	job->analyzeText = res.text;
}


static void runPermuteWorker(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt) {
	bool completionTokens = modelUsesCompletionTokenLimit(model);
	bool includeTemperature = !modelOmitsTemperature(model);
	bool lowReasoning = completionTokens;
	std::vector<ChatMessage> messages = {
		{"system", systemPrompt},
		{"user", userPrompt}
	};

	for (int round = 1; round <= MAX_PERMUTE_ROUNDS; round++) {
		{
			std::lock_guard<std::mutex> lock(job->mutex);
			if (job->cancelled) {
				job->busy = false;
				return;
			}
			job->activeRoundSending = round;
		}

		ModelCallResult res = callModelOnce(url, key, model, messages, true, completionTokens, includeTemperature, lowReasoning);

		if (!res.ok) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->busy = false;
			if (!job->cancelled) {
				job->permuteFailed = true;
				job->permuteError = res.text;
			}
			return;
		}

		messages.push_back({"assistant", res.text});

		std::string nextFeedback;
		bool shouldContinue = false;
		{
			std::unique_lock<std::mutex> lock(job->mutex);
			if (job->cancelled) {
				job->busy = false;
				return;
			}
			job->pendingRoundNumber = round;
			job->pendingRoundText = res.text;
			job->hasPendingRound = true;
			job->roundExecuted = false;
			job->continueNextRound = false;
			job->nextUserFeedback.clear();

			job->cv.wait(lock, [&]() {
				return job->roundExecuted || job->cancelled;
			});

			if (job->cancelled) {
				job->busy = false;
				return;
			}
			shouldContinue = job->continueNextRound;
			nextFeedback = job->nextUserFeedback;
		}

		if (!shouldContinue || round >= MAX_PERMUTE_ROUNDS) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->busy = false;
			if (!job->cancelled)
				job->permuteFinished = true;
			return;
		}

		messages.push_back({"user", nextFeedback});
	}

	std::lock_guard<std::mutex> lock(job->mutex);
	job->busy = false;
	if (!job->cancelled)
		job->permuteFinished = true;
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


struct ModuleRef {
	bool valid = false;
	bool isNew = false;
	int64_t id = -1;
	std::string alias;
	std::string raw;
};


static ModuleRef parseModuleRef(json_t* value) {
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


static std::string compactKey(std::string text) {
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


static std::string portKey(std::string text) {
	text = string::lowercase(text);
	std::string token;
	std::vector<std::string> tokens;
	auto flush = [&]() {
		if (token.empty())
			return;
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
	std::string out;
	for (size_t i = 0; i < tokens.size(); i++) {
		if (i)
			out.push_back(' ');
		out += tokens[i];
	}
	return out;
}


static int editDistance(const std::string& a, const std::string& b) {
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


static int portScore(const std::string& wantKey, const std::string& haveKey) {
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


static bool parseIdToken(const std::string& label, int* id) {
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


static std::string jsonTextValue(json_t* value) {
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


static bool parseLeadingNumber(const std::string& text, float* number) {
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
		if (equalFold(infos[i]->getName(), want) || equalFold(infos[i]->name, want) || equalFold(infos[i]->getFullName(), want))
			return i;
	}
	int id = -1;
	if (parseIdToken(want, &id) && id >= 0 && id < (int) infos.size() && infos[id])
		return id;
	std::string wantKey = portKey(want);
	int best = -1;
	int bestScore = 0;
	int second = 0;
	for (int i = 0; i < (int) infos.size(); i++) {
		if (!infos[i])
			continue;
		int score = std::max(portScore(wantKey, portKey(infos[i]->getName())), portScore(wantKey, portKey(infos[i]->name)));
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


static int findParamId(engine::Module* module, const std::string& label) {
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


static bool pluginMatches(plugin::Plugin* plugin, const std::string& slug, const std::string& key) {
	if (!plugin)
		return false;
	if (equalFold(plugin->slug, slug) || equalFold(plugin->name, slug) || equalFold(plugin->brand, slug))
		return true;
	if (key.empty())
		return false;
	return compactKey(plugin->slug) == key || compactKey(plugin->name) == key || compactKey(plugin->brand) == key;
}


static plugin::Plugin* findPlugin(const std::string& slug) {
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


static void collectPlugins(std::vector<plugin::Plugin*>& plugins) {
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


static plugin::Model* findInstalledModel(const std::string& pluginSlug, const std::string& modelSlug) {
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


struct PermuteRunState {
	history::ComplexAction* complex = NULL;
	std::vector<int64_t> contextIds;
	std::vector<int64_t> addedIds;
	std::map<std::string, int64_t> aliases;
	std::string combinedSummary;
	std::string lastSameReason;
	int totalApplied = 0;
	int totalFailures = 0;
	int roundsCompleted = 0;
	bool expectResearch = false;
	bool researchShown = false;
	int64_t selfModuleId = -1;

	void reset() {
		if (complex) {
			delete complex;
			complex = NULL;
		}
		contextIds.clear();
		addedIds.clear();
		aliases.clear();
		combinedSummary.clear();
		lastSameReason.clear();
		totalApplied = 0;
		totalFailures = 0;
		roundsCompleted = 0;
		expectResearch = false;
		researchShown = false;
	}
};


static engine::Module* resolveModule(const ModuleRef& ref, const PermuteRunState& run) {
	if (!ref.valid || !APP->engine)
		return NULL;
	if (!ref.alias.empty()) {
		auto it = run.aliases.find(ref.alias);
		if (it != run.aliases.end())
			return APP->engine->getModule(it->second);
		return NULL;
	}
	if (ref.isNew) {
		if (run.addedIds.empty())
			return NULL;
		if (ref.id <= 0)
			return APP->engine->getModule(run.addedIds.back());
		if (ref.id > (int64_t) run.addedIds.size())
			return NULL;
		return APP->engine->getModule(run.addedIds[(size_t) ref.id - 1]);
	}
	if (ref.id < 0)
		return NULL;
	return APP->engine->getModule(ref.id);
}


static bool moduleBoxHits(math::Rect box, ModuleWidget* ignore) {
	if (!APP->scene || !APP->scene->rack)
		return false;
	for (ModuleWidget* widget : APP->scene->rack->getModules()) {
		if (!widget || widget == ignore)
			continue;
		if (widget->box.intersects(box))
			return true;
	}
	return false;
}


static math::Vec placeNearContext(ModuleWidget* widget, const std::vector<int64_t>& contextIds) {
	if (!widget)
		return RACK_OFFSET;
	if (!APP->scene || !APP->scene->rack)
		return RACK_OFFSET;
	ModuleWidget* anchor = NULL;
	auto consider = [&](ModuleWidget* other) {
		if (!other)
			return;
		float edge = other->box.pos.x + other->box.size.x;
		float anchorEdge = anchor ? anchor->box.pos.x + anchor->box.size.x : 0.f;
		if (!anchor || edge > anchorEdge)
			anchor = other;
	};
	bool sawContext = false;
	for (int64_t id : contextIds) {
		ModuleWidget* other = APP->scene->rack->getModule(id);
		if (!other)
			continue;
		sawContext = true;
		consider(other);
	}
	if (!sawContext) {
		for (ModuleWidget* other : APP->scene->rack->getModules())
			consider(other);
	}
	if (!anchor)
		return RACK_OFFSET;
	float rawX = anchor->box.pos.x + anchor->box.size.x;
	float x = std::round((rawX - RACK_OFFSET.x) / RACK_GRID_WIDTH) * RACK_GRID_WIDTH + RACK_OFFSET.x;
	if (x < rawX - 0.5f)
		x += RACK_GRID_WIDTH;
	float y = std::round((anchor->box.pos.y - RACK_OFFSET.y) / RACK_GRID_HEIGHT) * RACK_GRID_HEIGHT + RACK_OFFSET.y;
	for (int step = 0; step < 400; step++) {
		math::Vec pos(x + step * RACK_GRID_WIDTH, y);
		if (!moduleBoxHits(math::Rect(pos, widget->box.size), widget))
			return pos;
	}
	return math::Vec(x, y);
}


static std::string realPortLines(engine::Module* module, bool onlyInput = false, bool onlyOutput = false) {
	if (!module)
		return "The module is missing.\n";
	std::string text;
	auto list = [&](bool input) {
		text += input ? "Input ports:\n" : "Output ports:\n";
		const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
		if (infos.empty()) {
			text += "None.\n";
			return;
		}
		int shown = std::min((int) infos.size(), 48);
		for (int i = 0; i < shown; i++)
			text += string::f("  id %d \"%s\"\n", i, quoteName(portName(module, input, i)).c_str());
		if ((int) infos.size() > shown)
			text += string::f("  ... (%d more ports)\n", (int) infos.size() - shown);
	};
	if (!onlyInput)
		list(false);
	if (!onlyOutput)
		list(true);
	return text;
}


static std::string realParamLines(engine::Module* module) {
	if (!module)
		return "The module is missing.\n";
	std::string text = "Parameters:\n";
	int shown = 0;
	for (engine::ParamQuantity* pq : module->paramQuantities) {
		if (!pq)
			continue;
		std::string label = pq->getLabel();
		if (label.empty())
			label = string::f("#%d", pq->paramId + 1);
		text += string::f("  id %d \"%s\" current=%s%s%s\n",
			pq->paramId,
			quoteName(label).c_str(),
			pq->getDisplayValueString().c_str(),
			pq->getUnit().c_str(),
			paramRangeText(pq).c_str());
		if (++shown >= 48) {
			text += "  The parameter list is truncated.\n";
			break;
		}
	}
	if (!shown)
		text += "None.\n";
	return text;
}


static std::string moduleInspectionForModel(engine::Module* module, const std::string& refAlias) {
	if (!module)
		return "";
	std::string text = string::f("Added moduleId %lld (%s)", (long long) module->id, moduleTitle(module).c_str());
	if (!refAlias.empty())
		text += string::f(" [ref=\"%s\"]", refAlias.c_str());
	if (module->model && module->model->plugin)
		text += string::f(" [plugin=%s, slug=%s]", module->model->plugin->slug.c_str(), module->model->slug.c_str());
	text += ":\n";
	text += realPortLines(module);
	text += realParamLines(module);
	return text;
}


static std::string moduleBriefSummary(engine::Module* module) {
	if (!module)
		return "";
	std::string pluginSlug = (module->model && module->model->plugin) ? module->model->plugin->slug : "";
	std::string modelSlug = module->model ? module->model->slug : "";
	int inputs = (int) module->inputInfos.size();
	int outputs = (int) module->outputInfos.size();
	int params = 0;
	for (engine::ParamQuantity* pq : module->paramQuantities) {
		if (pq)
			params++;
	}
	return string::f("Module id %lld (%s/%s). %d inputs, %d outputs, %d parameters.",
		(long long) module->id,
		pluginSlug.c_str(),
		modelSlug.c_str(),
		inputs,
		outputs,
		params);
}


static std::string activeModulesHint(const PermuteRunState& run) {
	if (!APP->scene || !APP->scene->rack)
		return "";
	std::string out = "Valid modules on the rack:\n";
	int shown = 0;
	for (ModuleWidget* mw : APP->scene->rack->getModules()) {
		engine::Module* m = mw ? mw->getModule() : NULL;
		if (!m)
			continue;
		out += string::f("  id %lld (%s)\n", (long long) m->id, moduleTitle(m).c_str());
		if (++shown >= 40)
			break;
	}
	if (!run.aliases.empty()) {
		out += "Defined ref aliases:\n";
		for (const auto& kv : run.aliases)
			out += string::f("  \"%s\" -> moduleId %lld\n", kv.first.c_str(), (long long) kv.second);
	}
	return out;
}


static std::string matchingInstalledModelsHint(const std::string& pluginSlug, const std::string& modelSlug) {
	std::vector<plugin::Plugin*> all;
	collectPlugins(all);
	std::string wantPlugin = compactKey(pluginSlug);
	std::string wantModel = compactKey(modelSlug);
	std::string out;
	int shown = 0;
	for (plugin::Plugin* p : all) {
		if (!p)
			continue;
		bool pMatch = wantPlugin.empty() || compactKey(p->slug).find(wantPlugin) != std::string::npos || compactKey(p->name).find(wantPlugin) != std::string::npos;
		for (plugin::Model* m : p->models) {
			if (!m || m->hidden)
				continue;
			bool mMatch = !wantModel.empty() && (compactKey(m->slug).find(wantModel) != std::string::npos || compactKey(m->name).find(wantModel) != std::string::npos);
			if (!pMatch && !mMatch)
				continue;
			if (wantPlugin.empty() && !mMatch)
				continue;
			if (out.empty())
				out = "Candidate installed modules:\n";
			out += string::f("  plugin=\"%s\", slug=\"%s\", name=\"%s\"\n", p->slug.c_str(), m->slug.c_str(), quoteName(m->name).c_str());
			if (++shown >= 16)
				return out;
		}
	}
	return out;
}


static bool moduleHasAnyCable(int64_t moduleId) {
	if (!APP->scene || !APP->scene->rack)
		return false;
	for (CableWidget* cw : APP->scene->rack->getCompleteCables()) {
		engine::Cable* c = cw ? cw->cable : NULL;
		if (!c || !c->outputModule || !c->inputModule)
			continue;
		if (c->outputModule->id == moduleId || c->inputModule->id == moduleId)
			return true;
	}
	return false;
}


static std::string portMissDiagnostic(engine::Module* outputModule, const std::string& outputLabel, int outputId, engine::Module* inputModule, const std::string& inputLabel, int inputId) {
	std::string detail;
	if (outputId < 0 && outputModule) {
		detail += string::f("Module %lld (%s) has no output port \"%s\".\n",
			(long long) outputModule->id,
			moduleTitle(outputModule).c_str(),
			outputLabel.c_str());
		detail += realPortLines(outputModule, false, true);
	}
	if (inputId < 0 && inputModule) {
		detail += string::f("Module %lld (%s) has no input port \"%s\".\n",
			(long long) inputModule->id,
			moduleTitle(inputModule).c_str(),
			inputLabel.c_str());
		detail += realPortLines(inputModule, true, false);
	}
	return detail;
}


static bool assignDisplayValue(engine::ParamQuantity* pq, json_t* valueJ) {
	if (!pq || !valueJ)
		return false;
	if (json_is_number(valueJ)) {
		pq->setDisplayValue((float) json_number_value(valueJ));
		return true;
	}
	if (!json_is_string(valueJ))
		return false;
	std::string text = json_string_value(valueJ);
	float before = pq->getImmediateValue();
	pq->setDisplayValueString(text);
	float range = std::fabs(pq->getMaxValue() - pq->getMinValue());
	float tolerance = std::max(1e-6f, range * 1e-6f);
	if (std::fabs(pq->getImmediateValue() - before) <= tolerance) {
		float number = 0.f;
		if (parseLeadingNumber(text, &number))
			pq->setDisplayValue(number);
	}
	return true;
}


struct RoundResult {
	int roundNumber = 1;
	bool parseError = false;
	bool modelDone = true;
	bool hasUnwiredAddedModules = false;
	bool shouldContinue = false;
	std::string continueReason;
	int appliedCount = 0;
	int failedCount = 0;
	std::string research;
	std::string explanation;
	std::string feedbackForModel;
	std::vector<ChainStep> steps;
};


static void pushRoundFail(RoundResult& result, const std::string& title, const std::string& uiDetail, const std::string& modelDiag) {
	result.failedCount++;
	ChainStep step;
	step.state = STEP_FAIL;
	step.title = title;
	step.detail = uiDetail;
	step.fullDetail = modelDiag.empty() ? uiDetail : (uiDetail.empty() ? modelDiag : (uiDetail + "\n" + modelDiag));
	step.open = false;
	result.steps.push_back(step);
}


static void pushRoundOk(RoundResult& result, PermuteRunState& run, const std::string& title, const std::string& uiDetail = "", const std::string& fullDetail = "") {
	run.combinedSummary += title + " ";
	ChainStep step;
	step.state = STEP_OK;
	step.title = title;
	step.detail = uiDetail;
	step.fullDetail = fullDetail;
	step.open = false;
	result.steps.push_back(step);
}


static void pushRoundNote(RoundResult& result, const std::string& title, const std::string& uiDetail = "", const std::string& fullDetail = "") {
	ChainStep step;
	step.state = STEP_OK;
	step.title = title;
	step.detail = uiDetail;
	step.fullDetail = fullDetail;
	step.open = false;
	result.steps.push_back(step);
}


static RoundResult executePermuteRound(const std::string& modelText, int roundNumber, PermuteRunState& run) {
	RoundResult result;
	result.roundNumber = roundNumber;
	run.roundsCompleted = roundNumber;

	std::string feedback = string::f("Round %d execution report:\n", roundNumber);
	std::string jsonText = extractJsonObject(modelText);
	json_error_t error;
	json_t* rootJ = jsonText.empty() ? NULL : json_loads(jsonText.c_str(), 0, &error);
	if (!rootJ) {
		result.parseError = true;
		result.modelDone = false;
		std::string fallback = redactKey(string::trim(modelText));
		if (fallback.size() > 1200)
			fallback.resize(1200);
		result.explanation = fallback;
		pushRoundFail(result, "The response is not valid.", "Rack skips this response.", "JSON parse error: return strictly one JSON object with keys explanation, actions, and done.");
		feedback += "ERROR: Your response was not a valid JSON object. Return strictly one JSON object with keys explanation, actions, and done (no extra text outside JSON).\n";
		result.feedbackForModel = feedback;
		result.shouldContinue = roundNumber < MAX_PERMUTE_ROUNDS;
		result.continueReason = "error";
		run.totalFailures++;
		return result;
	}
	DEFER({json_decref(rootJ);});

	json_t* explanationJ = jsonPick(rootJ, "explanation", "plan", "summary");
	if (!explanationJ)
		explanationJ = json_object_get(rootJ, "message");
	if (json_is_string(explanationJ))
		result.explanation = redactKey(string::trim(json_string_value(explanationJ)));

	json_t* researchJ = jsonPick(rootJ, "research", "study", "technique");
	if (json_is_string(researchJ))
		result.research = redactKey(string::trim(json_string_value(researchJ)));

	json_t* doneJ = json_object_get(rootJ, "done");
	if (json_is_boolean(doneJ))
		result.modelDone = json_boolean_value(doneJ);
	else
		result.modelDone = true;

	json_t* actionsJ = jsonPick(rootJ, "actions", "edits", "commands");
	if (!json_is_array(actionsJ)) {
		pushRoundFail(result, "The response has no actions.", "Rack skips this response.", "Missing or non-array actions field.");
		feedback += "ERROR: Your JSON object must include an \"actions\" array.\n";
		result.feedbackForModel = feedback;
		result.shouldContinue = roundNumber < MAX_PERMUTE_ROUNDS && run.totalApplied < MAX_TOTAL_ACTIONS;
		result.continueReason = "error";
		run.totalFailures++;
		return result;
	}

	int remainingBudget = std::max(0, MAX_TOTAL_ACTIONS - run.totalApplied);
	size_t maxThisRound = (size_t) std::min(MAX_ACTIONS_PER_ROUND, remainingBudget);
	size_t totalInJson = json_array_size(actionsJ);
	bool truncated = totalInJson > maxThisRound;
	size_t limit = std::min(maxThisRound, totalInJson);

	std::string okLog;
	std::string failLog;
	std::string addedDetails;

	for (size_t i = 0; i < limit; i++) {
		json_t* actionJ = json_array_get(actionsJ, i);
		if (!json_is_object(actionJ)) {
			std::string diag = string::f("Action %zu: not a JSON object.", i);
			pushRoundFail(result, "One action is not valid.", "Rack skips this action.", diag);
			failLog += "- " + diag + "\n";
			continue;
		}
		json_t* opJ = jsonPick(actionJ, "op", "type", "action");
		if (!json_is_string(opJ)) {
			std::string diag = string::f("Action %zu: missing \"op\" field.", i);
			pushRoundFail(result, "One action is not valid.", "Rack skips this action.", diag);
			failLog += "- " + diag + "\n";
			continue;
		}
		std::string op = string::lowercase(json_string_value(opJ));
		op.erase(std::remove(op.begin(), op.end(), '_'), op.end());
		op.erase(std::remove(op.begin(), op.end(), '-'), op.end());
		op.erase(std::remove(op.begin(), op.end(), ' '), op.end());

		try {
			if (op == "setparam" || op == "param") {
				ModuleRef mref = parseModuleRef(jsonPick(actionJ, "moduleId", "module", "id"));
				engine::Module* module = resolveModule(mref, run);
				if (!module) {
					std::string diag = string::f("Action %zu (setParam): module \"%s\" not found.\n%s", i, mref.raw.c_str(), activeModulesHint(run).c_str());
					pushRoundFail(result, "A module is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				json_t* paramJ = jsonPick(actionJ, "param", "paramId", "parameter");
				if (!paramJ)
					paramJ = json_object_get(actionJ, "name");
				std::string paramText = jsonTextValue(paramJ);
				int paramId = findParamId(module, paramText);
				if (paramId < 0 || paramId >= (int) module->paramQuantities.size() || !module->paramQuantities[paramId]) {
					std::string title = paramId == -2 ? "The parameter name is not unique." : "A parameter is missing.";
					std::string diag = string::f("Action %zu (setParam): module %lld (%s) has no unique parameter \"%s\".\n%s",
						i, (long long) module->id, moduleTitle(module).c_str(), paramText.c_str(), realParamLines(module).c_str());
					pushRoundFail(result, title, "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				engine::ParamQuantity* pq = module->getParamQuantity(paramId);
				if (!pq) {
					std::string diag = string::f("Action %zu (setParam): parameter id %d missing on module %lld (%s).\n%s",
						i, paramId, (long long) module->id, moduleTitle(module).c_str(), realParamLines(module).c_str());
					pushRoundFail(result, "A parameter is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				float oldValue = pq->getImmediateValue();
				std::string oldShown = pq->getDisplayValueString() + pq->getUnit();
				json_t* valueJ = jsonPick(actionJ, "value", "display", "text");
				if (!assignDisplayValue(pq, valueJ)) {
					std::string diag = string::f("Action %zu (setParam): missing or invalid value for module %lld (%s) param id %d \"%s\".\n%s",
						i, (long long) module->id, moduleTitle(module).c_str(), paramId, pq->getLabel().c_str(), realParamLines(module).c_str());
					pushRoundFail(result, "A parameter value is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				float newValue = pq->getImmediateValue();
				std::string newShown = pq->getDisplayValueString() + pq->getUnit();
				float range = std::fabs(pq->getMaxValue() - pq->getMinValue());
				float tolerance = std::max(1e-5f, range * 1e-5f);
				std::string detail = "The old value is " + oldShown + ".\nThe new value is " + newShown + ".\n" + string::f("The parameter id is %d.", paramId);
				std::string label = pq->getLabel();
				if (std::fabs(newValue - oldValue) <= tolerance && oldShown == newShown) {
					pushRoundNote(result, "The " + moduleLabel(module) + " " + label + " stays at " + oldShown + ".", detail);
					okLog += string::f("- Action %zu (setParam): module %lld (%s) param %d \"%s\" stayed at %s (no change).\n",
						i, (long long) module->id, moduleTitle(module).c_str(), paramId, label.c_str(), oldShown.c_str());
					continue;
				}
				history::ParamChange* change = new history::ParamChange;
				change->moduleId = module->id;
				change->paramId = paramId;
				change->oldValue = oldValue;
				change->newValue = newValue;
				run.complex->push(change);
				pushRoundOk(result, run, "The " + moduleLabel(module) + " " + label + " changes from " + oldShown + " to " + newShown + ".", detail);
				okLog += string::f("- Action %zu (setParam): module %lld (%s) param %d \"%s\": %s -> %s.\n",
					i, (long long) module->id, moduleTitle(module).c_str(), paramId, label.c_str(), oldShown.c_str(), newShown.c_str());
				result.appliedCount++;
				run.totalApplied++;
			}
			else if (op == "addcable" || op == "connect" || op == "cable") {
				ModuleRef outRef = parseModuleRef(jsonPick(actionJ, "outputModuleId", "fromModule", "outputModule"));
				ModuleRef inRef = parseModuleRef(jsonPick(actionJ, "inputModuleId", "toModule", "inputModule"));
				engine::Module* outputModule = resolveModule(outRef, run);
				engine::Module* inputModule = resolveModule(inRef, run);
				if (!outputModule || !inputModule) {
					std::string diag = string::f("Action %zu (addCable): module not found (outputModule=\"%s\", inputModule=\"%s\").\n%s",
						i, outRef.raw.c_str(), inRef.raw.c_str(), activeModulesHint(run).c_str());
					pushRoundFail(result, "A module is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				json_t* outPortJ = jsonPick(actionJ, "output", "outputPort", "from");
				if (!outPortJ)
					outPortJ = json_object_get(actionJ, "outputPortId");
				json_t* inPortJ = jsonPick(actionJ, "input", "inputPort", "to");
				if (!inPortJ)
					inPortJ = json_object_get(actionJ, "inputPortId");
				std::string outputLabel = jsonTextValue(outPortJ);
				std::string inputLabel = jsonTextValue(inPortJ);
				int outputId = findPortId(outputModule, false, outputLabel);
				int inputId = findPortId(inputModule, true, inputLabel);
				if (outputId < 0 || inputId < 0) {
					std::string diag = string::f("Action %zu (addCable): port not found.\n%s",
						i, portMissDiagnostic(outputModule, outputLabel, outputId, inputModule, inputLabel, inputId).c_str());
					pushRoundFail(result, "A port is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				bool exists = false;
				std::vector<CableWidget*> existingOnInput;
				for (CableWidget* widget : APP->scene->rack->getCompleteCables()) {
					engine::Cable* cable = widget ? widget->cable : NULL;
					if (!cable)
						continue;
					if (cable->outputModule == outputModule && cable->outputId == outputId && cable->inputModule == inputModule && cable->inputId == inputId) {
						exists = true;
						break;
					}
					if (cable->inputModule == inputModule && cable->inputId == inputId)
						existingOnInput.push_back(widget);
				}
				if (exists) {
					pushRoundNote(result, "The cable is already on the rack.");
					okLog += string::f("- Action %zu (addCable): cable %lld:%d -> %lld:%d already exists.\n",
						i, (long long) outputModule->id, outputId, (long long) inputModule->id, inputId);
					continue;
				}
				std::string replacedNote;
				for (CableWidget* oldCw : existingOnInput) {
					engine::Cable* oldC = oldCw->cable;
					if (oldC && oldC->outputModule && oldC->inputModule) {
						replacedNote += string::f("Rack replaced the cable from %s %s.\n",
							moduleLabel(oldC->outputModule).c_str(),
							portName(oldC->outputModule, false, oldC->outputId).c_str());
					}
					history::CableRemove* rm = new history::CableRemove;
					rm->setCable(oldCw);
					run.complex->push(rm);
					APP->scene->rack->removeCable(oldCw);
					delete oldCw;
				}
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
					std::string diag = string::f("Action %zu (addCable): Rack rejected cable widget for %lld:%d -> %lld:%d.\n%s",
						i, (long long) outputModule->id, outputId, (long long) inputModule->id, inputId,
						portMissDiagnostic(outputModule, outputLabel, -1, inputModule, inputLabel, -1).c_str());
					pushRoundFail(result, "A port is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				widget->color = APP->scene->rack->getNextCableColor();
				APP->scene->rack->addCable(widget);
				history::CableAdd* add = new history::CableAdd;
				add->setCable(widget);
				run.complex->push(add);
				std::string title = "A cable connects " + moduleLabel(outputModule) + " " + portName(outputModule, false, outputId) + " to " + moduleLabel(inputModule) + " " + portName(inputModule, true, inputId) + ".";
				pushRoundOk(result, run, title, string::trim(replacedNote));
				okLog += string::f("- Action %zu (addCable): connected %lld (%s) out %d \"%s\" -> %lld (%s) in %d \"%s\"%s.\n",
					i,
					(long long) outputModule->id, moduleTitle(outputModule).c_str(), outputId, portName(outputModule, false, outputId).c_str(),
					(long long) inputModule->id, moduleTitle(inputModule).c_str(), inputId, portName(inputModule, true, inputId).c_str(),
					existingOnInput.empty() ? "" : " (replaced existing input cable)");
				result.appliedCount++;
				run.totalApplied++;
			}
			else if (op == "removecable" || op == "disconnect") {
				CableWidget* found = NULL;
				json_t* cableIdJ = jsonPick(actionJ, "cableId", "cable", "id");
				if (cableIdJ && !jsonPick(actionJ, "outputModuleId", "fromModule", "inputModuleId")) {
					ModuleRef cref = parseModuleRef(cableIdJ);
					if (cref.valid && !cref.isNew && cref.alias.empty())
						found = APP->scene->rack->getCable(cref.id);
				}
				if (!found) {
					ModuleRef outRef = parseModuleRef(jsonPick(actionJ, "outputModuleId", "fromModule", "outputModule"));
					ModuleRef inRef = parseModuleRef(jsonPick(actionJ, "inputModuleId", "toModule", "inputModule"));
					engine::Module* outputModule = outRef.valid ? resolveModule(outRef, run) : NULL;
					engine::Module* inputModule = inRef.valid ? resolveModule(inRef, run) : NULL;
					if (!inputModule) {
						std::string diag = string::f("Action %zu (removeCable): module not found (outputModule=\"%s\", inputModule=\"%s\").\n%s",
							i, outRef.raw.c_str(), inRef.raw.c_str(), activeModulesHint(run).c_str());
						pushRoundFail(result, "A module is missing.", "Rack skips this action.", diag);
						failLog += "- " + diag + "\n";
						continue;
					}
					json_t* inPortJ = jsonPick(actionJ, "input", "inputPort", "to");
					if (!inPortJ)
						inPortJ = json_object_get(actionJ, "inputPortId");
					std::string inputLabel = jsonTextValue(inPortJ);
					int inputId = findPortId(inputModule, true, inputLabel);
					int outputId = -1;
					std::string outputLabel;
					if (outputModule) {
						json_t* outPortJ = jsonPick(actionJ, "output", "outputPort", "from");
						if (!outPortJ)
							outPortJ = json_object_get(actionJ, "outputPortId");
						outputLabel = jsonTextValue(outPortJ);
						outputId = findPortId(outputModule, false, outputLabel);
					}
					if (inputId < 0 || (outputModule && outputId < 0)) {
						std::string diag = string::f("Action %zu (removeCable): port not found.\n%s",
							i, portMissDiagnostic(outputModule, outputLabel, outputId, inputModule, inputLabel, inputId).c_str());
						pushRoundFail(result, "A port is missing.", "Rack skips this action.", diag);
						failLog += "- " + diag + "\n";
						continue;
					}
					for (CableWidget* widget : APP->scene->rack->getCompleteCables()) {
						engine::Cable* cable = widget ? widget->cable : NULL;
						if (!cable)
							continue;
						if (cable->inputModule == inputModule && cable->inputId == inputId) {
							if (!outputModule || (cable->outputModule == outputModule && cable->outputId == outputId)) {
								found = widget;
								break;
							}
						}
					}
				}
				if (!found || !found->cable || !found->cable->outputModule || !found->cable->inputModule) {
					std::string diag = string::f("Action %zu (removeCable): matching cable not found on the rack.", i);
					pushRoundFail(result, "The cable is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				engine::Module* om = found->cable->outputModule;
				engine::Module* im = found->cable->inputModule;
				int oid = found->cable->outputId;
				int iid = found->cable->inputId;
				std::string sentence = "Rack removes the cable from " + moduleLabel(om) + " " + portName(om, false, oid) + " to " + moduleLabel(im) + " " + portName(im, true, iid) + ".";
				history::CableRemove* remove = new history::CableRemove;
				remove->setCable(found);
				run.complex->push(remove);
				APP->scene->rack->removeCable(found);
				delete found;
				pushRoundOk(result, run, sentence);
				okLog += string::f("- Action %zu (removeCable): disconnected %lld:%d -> %lld:%d.\n",
					i, (long long) om->id, oid, (long long) im->id, iid);
				result.appliedCount++;
				run.totalApplied++;
			}
			else if (op == "addmodule" || op == "module") {
				json_t* slugJ = jsonPick(actionJ, "slug", "model", "module");
				json_t* pluginJ = jsonPick(actionJ, "plugin", "pluginSlug", "brand");
				json_t* refJ = jsonPick(actionJ, "ref", "alias", "id");
				std::string refAlias = json_is_string(refJ) ? string::trim(json_string_value(refJ)) : "";
				std::string wantSlug = json_is_string(slugJ) ? string::trim(json_string_value(slugJ)) : "";
				std::string pluginSlug = json_is_string(pluginJ) ? string::trim(json_string_value(pluginJ)) : "";
				if (wantSlug.empty()) {
					std::string diag = string::f("Action %zu (addModule): missing \"slug\" field.", i);
					pushRoundFail(result, "The module is not installed.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				plugin::Model* model = findInstalledModel(pluginSlug, wantSlug);
				if (!model) {
					std::string hint = matchingInstalledModelsHint(pluginSlug, wantSlug);
					std::string diag = string::f("Action %zu (addModule): model plugin=\"%s\" slug=\"%s\" is not installed.\n%s",
						i, pluginSlug.c_str(), wantSlug.c_str(), hint.c_str());
					pushRoundFail(result, "The module is not installed.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				engine::Module* module = model->createModule();
				if (!module) {
					std::string diag = string::f("Action %zu (addModule): failed to instantiate %s/%s.", i, pluginSlug.c_str(), wantSlug.c_str());
					pushRoundFail(result, "The module is not installed.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				APP->engine->addModule(module);
				ModuleWidget* widget = NULL;
				try {
					widget = model->createModuleWidget(module);
					if (!widget)
						throw Exception("The module has no panel.");
					widget->setPosition(placeNearContext(widget, run.contextIds));
					APP->scene->rack->addModule(widget);
				}
				catch (Exception&) {
					if (widget)
						delete widget;
					else {
						APP->engine->removeModule(module);
						delete module;
					}
					std::string diag = string::f("Action %zu (addModule): failed to create widget for %s/%s.", i, pluginSlug.c_str(), wantSlug.c_str());
					pushRoundFail(result, "The module is not installed.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				history::ModuleAdd* add = new history::ModuleAdd;
				add->setModule(widget);
				run.complex->push(add);
				run.addedIds.push_back(module->id);
				if (!refAlias.empty())
					run.aliases[string::lowercase(refAlias)] = module->id;
				std::string inspect = moduleInspectionForModel(module, refAlias);
				std::string brief = moduleBriefSummary(module);
				std::string title = string::f("The module %s (id %lld) is on the rack.", moduleLabel(module).c_str(), (long long) module->id);
				pushRoundOk(result, run, title, brief, inspect);
				okLog += string::f("- Action %zu (addModule): added %s as moduleId %lld%s.\n",
					i, moduleTitle(module).c_str(), (long long) module->id,
					refAlias.empty() ? "" : string::f(" (ref=\"%s\")", refAlias.c_str()).c_str());
				addedDetails += inspect + "\n";
				result.appliedCount++;
				run.totalApplied++;
			}
			else if (op == "removemodule" || op == "deletemodule") {
				ModuleRef mref = parseModuleRef(jsonPick(actionJ, "moduleId", "module", "id"));
				engine::Module* module = resolveModule(mref, run);
				if (!module) {
					std::string diag = string::f("Action %zu (removeModule): module \"%s\" not found.\n%s", i, mref.raw.c_str(), activeModulesHint(run).c_str());
					pushRoundFail(result, "A module is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				if (module->id == run.selfModuleId) {
					std::string diag = string::f("Action %zu (removeModule): Studio Engineer (moduleId %lld) must not remove itself.", i, (long long) module->id);
					pushRoundFail(result, "Studio Engineer must not remove itself.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				ModuleWidget* mw = APP->scene->rack->getModule(module->id);
				if (!mw) {
					std::string diag = string::f("Action %zu (removeModule): module widget %lld not found.", i, (long long) module->id);
					pushRoundFail(result, "A module is missing.", "Rack skips this action.", diag);
					failLog += "- " + diag + "\n";
					continue;
				}
				int64_t removedId = module->id;
				std::string removedName = moduleLabel(module);
				std::vector<CableWidget*> attached;
				for (CableWidget* cw : APP->scene->rack->getCompleteCables()) {
					engine::Cable* c = cw ? cw->cable : NULL;
					if (!c)
						continue;
					if (c->outputModule == module || c->inputModule == module)
						attached.push_back(cw);
				}
				for (CableWidget* cw : attached) {
					history::CableRemove* cr = new history::CableRemove;
					cr->setCable(cw);
					run.complex->push(cr);
					APP->scene->rack->removeCable(cw);
					delete cw;
				}
				history::ModuleRemove* mr = new history::ModuleRemove;
				mr->setModule(mw);
				run.complex->push(mr);
				APP->scene->rack->removeModule(mw);
				delete mw;
				run.addedIds.erase(std::remove(run.addedIds.begin(), run.addedIds.end(), removedId), run.addedIds.end());
				pushRoundOk(result, run, "Rack removes the module " + removedName + ".");
				okLog += string::f("- Action %zu (removeModule): removed moduleId %lld (%s) and %zu attached cables.\n",
					i, (long long) removedId, removedName.c_str(), attached.size());
				result.appliedCount++;
				run.totalApplied++;
			}
			else {
				std::string diag = string::f("Action %zu: unknown op \"%s\". Valid ops: addModule, removeModule, addCable, removeCable, setParam.", i, op.c_str());
				pushRoundFail(result, "One action is not valid.", "Rack skips this action.", diag);
				failLog += "- " + diag + "\n";
			}
		}
		catch (Exception& ex) {
			std::string diag = string::f("Action %zu: exception %s.", i, ex.what());
			pushRoundFail(result, "One action is not valid.", "Rack skips this action.", diag);
			failLog += "- " + diag + "\n";
		}
	}

	if (truncated) {
		pushRoundNote(result, string::f("Rack applies the first %zu actions in this round.", limit));
		okLog += string::f("- Note: truncated to %zu actions in this round (remaining budget %d).\n", limit, MAX_TOTAL_ACTIONS - run.totalApplied);
	}

	// Check whether any newly added modules still have zero cables connected.
	std::string unwiredInfo;
	for (int64_t id : run.addedIds) {
		engine::Module* m = APP->engine ? APP->engine->getModule(id) : NULL;
		if (!m)
			continue;
		if (m->inputInfos.empty() && m->outputInfos.empty())
			continue;
		if (!moduleHasAnyCable(id)) {
			result.hasUnwiredAddedModules = true;
			unwiredInfo += string::f("- moduleId %lld (%s) has zero cables connected.\n", (long long) id, moduleTitle(m).c_str());
			unwiredInfo += realPortLines(m);
		}
	}

	if (!okLog.empty())
		feedback += "Succeeded:\n" + okLog;
	if (!addedDetails.empty())
		feedback += "\nExact ports and parameters for newly added modules:\n" + addedDetails;
	if (!failLog.empty())
		feedback += "\nFailed actions (inspect the real IDs and names below and fix them):\n" + failLog;
	if (result.hasUnwiredAddedModules)
		feedback += "\nUnwired newly added modules (you must connect these into the signal chain):\n" + unwiredInfo;

	run.totalFailures += result.failedCount;

	bool canContinue = (roundNumber < MAX_PERMUTE_ROUNDS) && (run.totalApplied < MAX_TOTAL_ACTIONS);
	if (canContinue) {
		if (result.failedCount > 0) {
			result.shouldContinue = true;
			result.continueReason = "error";
			feedback += "\nNext step: fix every failed action using the exact moduleIds, port ids/names, and parameter ids/labels shown above, finish any remaining wiring or tuning, and set \"done\": true when finished.\n";
		}
		else if (result.hasUnwiredAddedModules) {
			result.shouldContinue = true;
			result.continueReason = "unwired";
			feedback += "\nNext step: connect the unwired newly added modules into the existing signal chain using their exact port ids/names above, tune their parameters meaningfully, and set \"done\": true when finished.\n";
		}
		else if (!result.modelDone) {
			result.shouldContinue = true;
			result.continueReason = "continue";
			feedback += "\nNext step: continue your plan with the next actions and set \"done\": true when finished.\n";
		}
		else if (run.totalApplied == 0) {
			result.shouldContinue = true;
			result.continueReason = "empty";
			feedback += "\nZero changes took effect. Produce concrete addModule, addCable, removeCable, or setParam actions using exact IDs from the snapshot, and set \"done\": true when finished.\n";
		}
	}

	result.feedbackForModel = feedback;
	return result;
}

// Chain of thought in the transcript. paintChain draws each step.
// A Research step, when present, sits before the plan step.
// Each step has a summary, a status mark, and optional detail.


static bool prepareNotes(NVGcontext* vg) {
	if (!vg || !APP->window)
		return false;
	std::shared_ptr<Font> font = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
	if (!font || font->handle < 0)
		return false;
	nvgFontFaceId(vg, font->handle);
	nvgFontSize(vg, NOTES_FONT_SIZE);
	nvgTextLineHeight(vg, 1.25f);
	nvgFillColor(vg, TEXT_TITLE);
	return true;
}


static NVGcolor summaryColor(StepState state) {
	if (state == STEP_FAIL)
		return TEXT_FAIL;
	if (state == STEP_RUN || state == STEP_WAIT)
		return TEXT_MUTED;
	return TEXT_TITLE;
}


static NVGcolor stepTitleColor(StepState state) {
	if (state == STEP_FAIL)
		return TEXT_FAIL;
	return TEXT_TITLE;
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


static void drawStepMark(NVGcontext* vg, float x, float y, StepState state, bool open, bool summary, NVGcolor color) {
	float cy = y + 7.f;
	nvgStrokeColor(vg, color);
	nvgFillColor(vg, color);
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
			NVGcolor summaryTone = summaryColor(line.summaryState);
			drawStepMark(vg, x, y, line.summaryState, line.open, true, summaryTone);
			nvgFillColor(vg, summaryTone);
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
			NVGcolor rule = TEXT_MUTED;
			rule.a = 0.45f;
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
				NVGcolor mark = step.state == STEP_WAIT || step.state == STEP_RUN ? TEXT_MUTED : stepTitleColor(step.state);
				drawStepMark(vg, x + 14.f, y, step.state, step.open, false, mark);
				nvgFillColor(vg, stepTitleColor(step.state));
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
					nvgFillColor(vg, TEXT_DETAIL);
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
				nvgFillColor(vg, TEXT_MUTED);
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
					nvgFillColor(vg, TEXT_TITLE);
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
	static constexpr float PAD_X = 8.f;

	struct UndoSnapshot {
		std::string text;
		int cursor = 0;
		int selection = 0;
	};

	std::function<void()> onSubmit;
	std::function<void(const std::string&)> onEdit;
	double caretEpoch = 0.0;
	double lastDoubleClickTime = -10.0;
	float scrollX = 0.f;
	bool draggingSelect = false;
	bool suppressEditCallback = false;
	std::vector<UndoSnapshot> undoStack;
	std::vector<UndoSnapshot> redoStack;

	void showCaret() {
		caretEpoch = system::getTime();
	}

	bool caretVisible() const {
		if (!APP->event || this != APP->event->selectedWidget)
			return false;
		double elapsed = system::getTime() - caretEpoch;
		if (elapsed < 0.0)
			elapsed = 0.0;
		return std::fmod(elapsed, 1.0) < 0.5;
	}

	void clampIndices() {
		int len = (int) text.size();
		cursor = math::clamp(cursor, 0, len);
		selection = math::clamp(selection, 0, len);
	}

	static bool isWordByte(unsigned char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
	}

	int prevWordPos(int pos) const {
		int i = math::clamp(pos, 0, (int) text.size());
		while (i > 0) {
			int prev = string::UTF8PrevCodepoint(text, i);
			if (isWordByte((unsigned char) text[prev]))
				break;
			i = prev;
		}
		while (i > 0) {
			int prev = string::UTF8PrevCodepoint(text, i);
			if (!isWordByte((unsigned char) text[prev]))
				break;
			i = prev;
		}
		return i;
	}

	int nextWordPos(int pos) const {
		int len = (int) text.size();
		int i = math::clamp(pos, 0, len);
		while (i < len && !isWordByte((unsigned char) text[i]))
			i = string::UTF8NextCodepoint(text, i);
		while (i < len && isWordByte((unsigned char) text[i]))
			i = string::UTF8NextCodepoint(text, i);
		return i;
	}

	void selectWordAt(int pos) {
		int len = (int) text.size();
		if (len == 0) {
			cursor = selection = 0;
			return;
		}
		int p = math::clamp(pos, 0, len);
		if (p == len && p > 0)
			p = string::UTF8PrevCodepoint(text, p);
		bool word = isWordByte((unsigned char) text[p]);
		int start = p;
		while (start > 0) {
			int prev = string::UTF8PrevCodepoint(text, start);
			if (isWordByte((unsigned char) text[prev]) != word)
				break;
			start = prev;
		}
		int end = string::UTF8NextCodepoint(text, p);
		while (end < len && isWordByte((unsigned char) text[end]) == word)
			end = string::UTF8NextCodepoint(text, end);
		selection = start;
		cursor = end;
	}

	void pushUndo() {
		clampIndices();
		if (!undoStack.empty() && undoStack.back().text == text)
			return;
		UndoSnapshot snap;
		snap.text = text;
		snap.cursor = cursor;
		snap.selection = selection;
		undoStack.push_back(snap);
		if (undoStack.size() > 100)
			undoStack.erase(undoStack.begin());
		redoStack.clear();
	}

	void performUndo() {
		if (undoStack.empty())
			return;
		UndoSnapshot cur;
		cur.text = text;
		cur.cursor = cursor;
		cur.selection = selection;
		redoStack.push_back(cur);
		UndoSnapshot prev = undoStack.back();
		undoStack.pop_back();
		text = prev.text;
		cursor = prev.cursor;
		selection = prev.selection;
		clampIndices();
		ChangeEvent eChange;
		onChange(eChange);
	}

	void performRedo() {
		if (redoStack.empty())
			return;
		UndoSnapshot cur;
		cur.text = text;
		cur.cursor = cursor;
		cur.selection = selection;
		undoStack.push_back(cur);
		UndoSnapshot next = redoStack.back();
		redoStack.pop_back();
		text = next.text;
		cursor = next.cursor;
		selection = next.selection;
		clampIndices();
		ChangeEvent eChange;
		onChange(eChange);
	}

	void setExternalText(const std::string& value, bool clearHistory) {
		suppressEditCallback = true;
		text = value;
		cursor = selection = (int) text.size();
		scrollX = 0.f;
		if (clearHistory) {
			undoStack.clear();
			redoStack.clear();
		}
		suppressEditCallback = false;
	}

	void pasteSingleLine() {
		const char* raw = glfwGetClipboardString(APP->window->win);
		if (!raw)
			return;
		std::string clean;
		for (const char* p = raw; *p; p++) {
			if (*p == '\r')
				continue;
			if (*p == '\n' || *p == '\t')
				clean.push_back(' ');
			else
				clean.push_back(*p);
		}
		if (clean.empty() && cursor == selection)
			return;
		pushUndo();
		insertText(clean);
	}

	float textAdvanceAt(NVGcontext* vg, int index) const {
		if (index <= 0 || text.empty())
			return 0.f;
		index = std::min(index, (int) text.size());
		return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), text.c_str() + index, NULL);
	}

	void ensureCaretVisible(NVGcontext* vg) {
		clampIndices();
		float viewW = std::max(8.f, box.size.x - PAD_X * 2.f);
		float totalW = textAdvanceAt(vg, (int) text.size());
		if (totalW <= viewW) {
			scrollX = 0.f;
			return;
		}
		float caretX = textAdvanceAt(vg, cursor);
		if (caretX - scrollX < 0.f)
			scrollX = std::max(0.f, caretX - 12.f);
		else if (caretX - scrollX > viewW - 2.f)
			scrollX = caretX - (viewW - 2.f);
		float maxScroll = std::max(0.f, totalW - viewW + 4.f);
		scrollX = math::clamp(scrollX, 0.f, maxScroll);
	}

	void onSelect(const SelectEvent& e) override {
		showCaret();
		TextField::onSelect(e);
	}

	void onDeselect(const DeselectEvent& e) override {
		draggingSelect = false;
		TextField::onDeselect(e);
	}

	void onAction(const ActionEvent& e) override {
		if (onSubmit)
			onSubmit();
	}

	void onChange(const ChangeEvent& e) override {
		clampIndices();
		showCaret();
		if (!suppressEditCallback && onEdit)
			onEdit(text);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			clampIndices();
			double now = system::getTime();
			if (now - lastDoubleClickTime <= 0.35) {
				selectAll();
				lastDoubleClickTime = -10.0;
			}
			else {
				int pos = getTextPosition(e.pos);
				if (e.mods & GLFW_MOD_SHIFT)
					cursor = pos;
				else
					cursor = selection = pos;
			}
			draggingSelect = true;
			showCaret();
			e.consume(this);
			return;
		}
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			draggingSelect = false;
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			createContextMenu();
			e.consume(this);
			return;
		}
		e.consume(this);
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		clampIndices();
		selectWordAt(cursor);
		lastDoubleClickTime = system::getTime();
		showCaret();
	}

	void onDragStart(const DragStartEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
			draggingSelect = true;
			showCaret();
		}
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (!draggingSelect || e.button != GLFW_MOUSE_BUTTON_LEFT || !APP->scene)
			return;
		float zoom = getRelativeZoom(NULL);
		if (!(zoom > 0.f) || !std::isfinite(zoom))
			zoom = 1.f;
		math::Vec localPos = APP->scene->getMousePos().minus(getRelativeOffset(math::Vec(0.f, 0.f), NULL)).div(zoom);
		cursor = getTextPosition(localPos);
		if (APP->window && APP->window->vg) {
			NVGcontext* vg = APP->window->vg;
			nvgSave(vg);
			if (prepareNotes(vg)) {
				nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				ensureCaretVisible(vg);
			}
			nvgRestore(vg);
		}
		showCaret();
	}

	void onDragEnd(const DragEndEvent& e) override {
		draggingSelect = false;
	}

	void onDragHover(const DragHoverEvent& e) override {
		OpaqueWidget::onDragHover(e);
	}

	void onSelectText(const SelectTextEvent& e) override {
		if (e.codepoint < 32 || e.codepoint == 127) {
			e.consume(this);
			return;
		}
		pushUndo();
		std::u32string s32(1, char32_t(e.codepoint));
		std::string s8 = string::UTF32toUTF8(s32);
		insertText(s8);
		showCaret();
		e.consume(this);
	}

	void onSelectKey(const SelectKeyEvent& e) override {
#if defined ARCH_MAC
		const int WORD_MOD = RACK_MOD_ALT;
#else
		const int WORD_MOD = RACK_MOD_CTRL;
#endif
		// Allow Cmd+Q / Ctrl+Q to quit Rack cleanly.
		if (e.isKeyCommand(GLFW_KEY_Q, RACK_MOD_CTRL))
			return;

		clampIndices();

		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			bool handled = false;
			int mods = e.mods & RACK_MOD_MASK;

			// Backspace variants
			if (e.key == GLFW_KEY_BACKSPACE) {
				pushUndo();
				if (cursor != selection) {
					insertText("");
				}
#if defined ARCH_MAC
				else if (mods == RACK_MOD_CTRL) {
					cursor = 0;
					insertText("");
				}
#endif
				else if (mods == WORD_MOD) {
					cursor = prevWordPos(cursor);
					insertText("");
				}
				else {
					cursor = string::UTF8PrevCodepoint(text, cursor);
					insertText("");
				}
				handled = true;
			}
			// Delete variants
			else if (e.key == GLFW_KEY_DELETE) {
				pushUndo();
				if (cursor != selection) {
					insertText("");
				}
#if defined ARCH_MAC
				else if (mods == RACK_MOD_CTRL) {
					cursor = (int) text.size();
					insertText("");
				}
#endif
				else if (mods == WORD_MOD) {
					cursor = nextWordPos(cursor);
					insertText("");
				}
				else {
					cursor = string::UTF8NextCodepoint(text, cursor);
					insertText("");
				}
				handled = true;
			}
			// Left arrow
			else if (e.key == GLFW_KEY_LEFT) {
				bool shift = (mods & GLFW_MOD_SHIFT) != 0;
				int base = mods & ~GLFW_MOD_SHIFT;
#if defined ARCH_MAC
				if (base == RACK_MOD_CTRL) {
					cursor = 0;
					if (!shift)
						selection = cursor;
				}
				else
#endif
				if (base == WORD_MOD) {
					cursor = prevWordPos(cursor);
					if (!shift)
						selection = cursor;
				}
				else if (base == 0) {
					if (!shift && selection != cursor)
						cursor = selection = std::min(selection, cursor);
					else {
						cursor = string::UTF8PrevCodepoint(text, cursor);
						if (!shift)
							selection = cursor;
					}
				}
				handled = true;
			}
			// Right arrow
			else if (e.key == GLFW_KEY_RIGHT) {
				bool shift = (mods & GLFW_MOD_SHIFT) != 0;
				int base = mods & ~GLFW_MOD_SHIFT;
#if defined ARCH_MAC
				if (base == RACK_MOD_CTRL) {
					cursor = (int) text.size();
					if (!shift)
						selection = cursor;
				}
				else
#endif
				if (base == WORD_MOD) {
					cursor = nextWordPos(cursor);
					if (!shift)
						selection = cursor;
				}
				else if (base == 0) {
					if (!shift && selection != cursor)
						cursor = selection = std::max(selection, cursor);
					else {
						cursor = string::UTF8NextCodepoint(text, cursor);
						if (!shift)
							selection = cursor;
					}
				}
				handled = true;
			}
			// Home / Up -> start of line
			else if (e.key == GLFW_KEY_HOME || e.key == GLFW_KEY_UP) {
				bool shift = (mods & GLFW_MOD_SHIFT) != 0;
				cursor = 0;
				if (!shift)
					selection = cursor;
				handled = true;
			}
			// End / Down -> end of line
			else if (e.key == GLFW_KEY_END || e.key == GLFW_KEY_DOWN) {
				bool shift = (mods & GLFW_MOD_SHIFT) != 0;
				cursor = (int) text.size();
				if (!shift)
					selection = cursor;
				handled = true;
			}
			// Cmd/Ctrl+A: Select all
			else if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
				selectAll();
				handled = true;
			}
			// Cmd/Ctrl+C: Copy
			else if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
				copyClipboard();
				handled = true;
			}
			// Cmd/Ctrl+X: Cut
			else if (e.isKeyCommand(GLFW_KEY_X, RACK_MOD_CTRL)) {
				if (cursor != selection) {
					pushUndo();
					cutClipboard();
				}
				handled = true;
			}
			// Cmd/Ctrl+V: Paste (single-line normalized)
			else if (e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL)) {
				pasteSingleLine();
				handled = true;
			}
			// Cmd/Ctrl+Z: Undo text
			else if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
				performUndo();
				handled = true;
			}
			// Cmd/Ctrl+Shift+Z or Ctrl+Y: Redo text
			else if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)
#if !defined ARCH_MAC
				|| e.isKeyCommand(GLFW_KEY_Y, RACK_MOD_CTRL)
#endif
			) {
				performRedo();
				handled = true;
			}
			// Enter / Keypad Enter
			else if (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER) {
				if (mods == 0) {
					ActionEvent eAction;
					onAction(eAction);
				}
				// Shift+Enter is intentionally ignored in single-line prompt and consumed.
				handled = true;
			}
			// Escape: unfocus cleanly without leaking to Rack fullscreen toggle
			else if (e.key == GLFW_KEY_ESCAPE) {
				if (APP->event)
					APP->event->setSelectedWidget(NULL);
				e.consume(this);
				return;
			}

			clampIndices();
			if (handled)
				showCaret();
		}

		// Consume ALL keys (press, repeat, release, held) while focused so Rack global hotkeys
		// and MIDI keyboard notes never leak through while typing.
		e.consume(this);
	}

	void draw(const DrawArgs& args) override {
		if (!prepareNotes(args.vg))
			return;
		clampIndices();
		nvgSave(args.vg);
		nvgScissor(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		bool focused = APP->event && this == APP->event->selectedWidget;
		ensureCaretVisible(args.vg);

		float originX = PAD_X - scrollX;
		float midY = box.size.y * 0.5f;

		// Subtle focus top accent when active.
		if (focused) {
			NVGcolor focusLine = TEXT_TITLE;
			focusLine.a = 0.32f;
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, 0.f, 0.5f);
			nvgLineTo(args.vg, box.size.x, 0.5f);
			nvgStrokeColor(args.vg, focusLine);
			nvgStrokeWidth(args.vg, 1.f);
			nvgStroke(args.vg);
		}

		// Draw selection highlight behind text.
		if (focused && !text.empty()) {
			int begin = std::min(cursor, selection);
			int end = std::max(cursor, selection);
			if (begin != end) {
				float x0 = originX + textAdvanceAt(args.vg, begin);
				float x1 = originX + textAdvanceAt(args.vg, end);
				nvgBeginPath(args.vg);
				nvgRect(args.vg, x0, 4.f, std::max(1.f, x1 - x0), box.size.y - 8.f);
				NVGcolor fill = TEXT_TITLE;
				fill.a = 0.24f;
				nvgFillColor(args.vg, fill);
				nvgFill(args.vg);
			}
		}

		// Draw text or placeholder (single pass).
		if (text.empty()) {
			if (!placeholder.empty()) {
				nvgFillColor(args.vg, TEXT_MUTED);
				nvgText(args.vg, PAD_X, midY, placeholder.c_str(), NULL);
			}
		}
		else {
			nvgFillColor(args.vg, TEXT_TITLE);
			nvgText(args.vg, originX, midY, text.c_str(), NULL);
		}

		// Draw caret.
		if (focused && caretVisible()) {
			float caretX = text.empty() ? PAD_X : (originX + textAdvanceAt(args.vg, cursor));
			caretX = math::clamp(caretX, 1.f, std::max(1.f, box.size.x - 1.f));
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, caretX, 5.f);
			nvgLineTo(args.vg, caretX, box.size.y - 5.f);
			nvgStrokeColor(args.vg, TEXT_TITLE);
			nvgStrokeWidth(args.vg, 1.25f);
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
		float totalW = textAdvanceAt(vg, (int) text.size());
		float target = mousePos.x - PAD_X + scrollX;
		if (target <= 0.f) {
			nvgRestore(vg);
			return 0;
		}
		if (target >= totalW) {
			nvgRestore(vg);
			return (int) text.size();
		}

		std::vector<NVGglyphPosition> glyphs(text.size() + 1);
		int nglyphs = nvgTextGlyphPositions(vg, 0.f, 0.f, text.c_str(), text.c_str() + text.size(), glyphs.data(), (int) glyphs.size());
		int best = (int) text.size();
		for (int i = 0; i < nglyphs; i++) {
			float startX = glyphs[i].x;
			float endX = (i + 1 < nglyphs) ? glyphs[i + 1].x : totalW;
			float midX = 0.5f * (startX + endX);
			if (target < midX) {
				best = (int) (glyphs[i].str - text.c_str());
				break;
			}
		}
		nvgRestore(vg);
		return math::clamp(best, 0, (int) text.size());
	}
};


// Lucide expand: four corners move outward. Lucide x: two strokes.
// Drawn in NanoVG so the module and the floating panel share one glyph.
static void drawCornerIcon(NVGcontext* vg, math::Rect box, NVGcolor color, bool closeIcon) {
	float pad = 4.f;
	float side = std::min(box.size.x, box.size.y) - pad * 2.f;
	if (side < 8.f)
		side = std::min(box.size.x, box.size.y);
	float scale = side / 24.f;
	float ox = box.pos.x + (box.size.x - side) * 0.5f;
	float oy = box.pos.y + (box.size.y - side) * 0.5f;
	nvgSave(vg);
	nvgTranslate(vg, ox, oy);
	nvgScale(vg, scale, scale);
	nvgBeginPath(vg);
	if (closeIcon) {
		nvgMoveTo(vg, 18.f, 6.f);
		nvgLineTo(vg, 6.f, 18.f);
		nvgMoveTo(vg, 6.f, 6.f);
		nvgLineTo(vg, 18.f, 18.f);
	}
	else {
		nvgMoveTo(vg, 21.f, 16.f);
		nvgLineTo(vg, 21.f, 21.f);
		nvgLineTo(vg, 16.f, 21.f);
		nvgMoveTo(vg, 15.f, 15.f);
		nvgLineTo(vg, 21.f, 21.f);
		nvgMoveTo(vg, 21.f, 8.f);
		nvgLineTo(vg, 21.f, 3.f);
		nvgLineTo(vg, 16.f, 3.f);
		nvgMoveTo(vg, 15.f, 9.f);
		nvgLineTo(vg, 21.f, 3.f);
		nvgMoveTo(vg, 3.f, 16.f);
		nvgLineTo(vg, 3.f, 21.f);
		nvgLineTo(vg, 8.f, 21.f);
		nvgMoveTo(vg, 3.f, 21.f);
		nvgLineTo(vg, 9.f, 15.f);
		nvgMoveTo(vg, 3.f, 8.f);
		nvgLineTo(vg, 3.f, 3.f);
		nvgLineTo(vg, 8.f, 3.f);
		nvgMoveTo(vg, 9.f, 9.f);
		nvgLineTo(vg, 3.f, 3.f);
	}
	nvgStrokeColor(vg, color);
	nvgStrokeWidth(vg, 2.f);
	nvgLineCap(vg, NVG_ROUND);
	nvgLineJoin(vg, NVG_ROUND);
	nvgStroke(vg);
	nvgRestore(vg);
}


// Lucide copy (two stacked sheets) and Lucide check (confirmation state).
static void drawCopyIcon(NVGcontext* vg, math::Rect box, NVGcolor color, bool checked) {
	float pad = 4.f;
	float side = std::min(box.size.x, box.size.y) - pad * 2.f;
	if (side < 8.f)
		side = std::min(box.size.x, box.size.y);
	float scale = side / 24.f;
	float ox = box.pos.x + (box.size.x - side) * 0.5f;
	float oy = box.pos.y + (box.size.y - side) * 0.5f;
	nvgSave(vg);
	nvgTranslate(vg, ox, oy);
	nvgScale(vg, scale, scale);
	nvgBeginPath(vg);
	if (checked) {
		nvgMoveTo(vg, 20.f, 6.f);
		nvgLineTo(vg, 9.f, 17.f);
		nvgLineTo(vg, 4.f, 12.f);
	}
	else {
		nvgRoundedRect(vg, 8.f, 8.f, 14.f, 14.f, 2.f);
		nvgMoveTo(vg, 4.f, 16.f);
		nvgArcTo(vg, 2.f, 16.f, 2.f, 14.f, 2.f);
		nvgLineTo(vg, 2.f, 4.f);
		nvgArcTo(vg, 2.f, 2.f, 4.f, 2.f, 2.f);
		nvgLineTo(vg, 14.f, 2.f);
		nvgArcTo(vg, 16.f, 2.f, 16.f, 4.f, 2.f);
	}
	nvgStrokeColor(vg, color);
	nvgStrokeWidth(vg, 2.f);
	nvgLineCap(vg, NVG_ROUND);
	nvgLineJoin(vg, NVG_ROUND);
	nvgStroke(vg);
	nvgRestore(vg);
}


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
		nvgFillColor(args.vg, enabled ? TEXT_TITLE : TEXT_MUTED);
		nvgText(args.vg, box.size.x * 0.5f, box.size.y * 0.5f, "Send", NULL);
		nvgRestore(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
			if (e.action == GLFW_PRESS && enabled && action)
				action();
			return;
		}
		OpaqueWidget::onButton(e);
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
	double* copiedUntil = NULL;
	std::string* contextLine = NULL;
	std::function<void()> onSend;
	std::function<void(bool)> onMode;
	std::function<void()> onCopy;
	std::function<void()> onExpand;
	std::function<void(int, int)> onToggle;
	Conversation* conversation = NULL;
	Transcript* transcript = NULL;
	PromptField* prompt = NULL;
	SendButton* sendButton = NULL;
	math::Rect analyzeBox;
	math::Rect permuteBox;
	math::Rect copyBox;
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
		copiedUntil = NULL;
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
		float iconRight = w - 22.f;
		float iconW = std::max(ICON_HIT, 24.f);
		float iconH = std::max(ICON_HIT, HEADER_H);
		expandBox = math::Rect(math::Vec(iconRight - iconW, 0.f), math::Vec(iconW, iconH));
		copyBox = math::Rect(math::Vec(expandBox.pos.x - 2.f - iconW, 0.f), math::Vec(iconW, iconH));
		float right = copyBox.pos.x - 10.f;
		float analyzeW = widthOf("Analyze");
		analyzeBox = math::Rect(math::Vec(right - analyzeW, 0.f), math::Vec(analyzeW + 2.f, HEADER_H));
		right = analyzeBox.pos.x - 12.f;
		float permuteW = widthOf("Permute");
		permuteBox = math::Rect(math::Vec(right - permuteW, 0.f), math::Vec(permuteW + 2.f, HEADER_H));
		float titleW = widthOf("Studio Engineer");
		showContext = false;
		if (contextLine && !contextLine->empty()) {
			float contextW = fontOk ? notesTextWidth(vg, contextLine->c_str()) : 7.2f * (float) contextLine->size();
			if (8.f + titleW + 12.f + contextW < permuteBox.pos.x - 8.f)
				showContext = true;
		}
		if (vg)
			nvgRestore(vg);
	}

	void step() override {
		if (!live)
			return;
		if (prompt && promptText && APP->event && prompt != APP->event->selectedWidget && prompt->text != *promptText)
			prompt->setExternalText(*promptText, false);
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
			prompt->box.pos = Vec(0.f, h - PROMPT_H);
			prompt->box.size = Vec(std::max(20.f, w - 56.f), PROMPT_H);
		}
		layoutHeader(APP->window ? APP->window->vg : NULL);
		Widget::step();
	}

	void drawHeader(NVGcontext* vg) {
		if (!prepareNotes(vg))
			return;
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		float cy = HEADER_H * 0.5f;
		nvgFillColor(vg, TEXT_TITLE);
		nvgText(vg, 8.f, cy, "Studio Engineer", NULL);
		if (showContext && contextLine) {
			float titleW = notesTextWidth(vg, "Studio Engineer");
			nvgFillColor(vg, TEXT_DETAIL);
			nvgText(vg, 8.f + titleW + 12.f, cy, contextLine->c_str(), NULL);
		}
		auto modeText = [&](const char* label, math::Rect box, bool active) {
			nvgFillColor(vg, active ? TEXT_TITLE : TEXT_MUTED);
			nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			nvgText(vg, box.pos.x, cy, label, NULL);
			if (active) {
				nvgBeginPath(vg);
				nvgMoveTo(vg, box.pos.x, HEADER_H - 3.f);
				nvgLineTo(vg, box.pos.x + box.size.x - 2.f, HEADER_H - 3.f);
				nvgStrokeColor(vg, TEXT_TITLE);
				nvgStrokeWidth(vg, 1.f);
				nvgStroke(vg);
			}
		};
		bool permute = permuteMode && *permuteMode;
		modeText("Permute", permuteBox, permute);
		modeText("Analyze", analyzeBox, !permute);
		bool copied = copiedUntil && (*copiedUntil > system::getTime());
		bool hasLines = lines && !lines->empty();
		NVGcolor copyColor = copied ? TEXT_TITLE : (hasLines ? TEXT_DETAIL : TEXT_MUTED);
		drawCopyIcon(vg, copyBox, copyColor, copied);
		drawCornerIcon(vg, expandBox, TEXT_TITLE, floating);
		float markX = box.size.x - 12.f;
		bool ok = apiOk && *apiOk;
		nvgBeginPath(vg);
		nvgCircle(vg, markX, cy, 3.2f);
		if (ok) {
			nvgFillColor(vg, TEXT_TITLE);
			nvgFill(vg);
		}
		else {
			nvgStrokeColor(vg, TEXT_MUTED);
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}
		NVGcolor rule = TEXT_MUTED;
		rule.a = 0.45f;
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
		else if (copyBox.contains(e.pos)) {
			if (onCopy)
				onCopy();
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
		nvgStrokeColor(args.vg, TEXT_MUTED);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStroke(args.vg);
		Widget::draw(args);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		Widget::onHoverScroll(e);
		if (!e.isConsumed())
			e.consume(this);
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


static bool commandWord(const std::string& word) {
	static const char* words[] = {
		"a", "an", "the", "and", "or", "of", "to", "for", "with", "on", "in", "into", "from",
		"add", "remove", "change", "make", "set", "connect", "disconnect", "cable", "cables",
		"module", "modules", "patch", "new", "more", "some", "another", "please", "permute",
		"not", "interesting", "louder", "quieter", "this", "that", "it", "its", "be", "is",
		"are", "do", "only", "level", "levels", "mix", "channel", "channels", "audio", "sound",
		"rack", "use", "want", "need", "can", "will", "must", "up", "down", "left", "right",
		"few", "bit", "little", "very", "existing", "current", "whole", "all", "vco", "lfo",
		"vca", "vcf", "adsr", "eq", "fm", "cv", "clock", "gate", "out", "output", "input"
	};
	for (const char* item : words) {
		if (word == item)
			return true;
	}
	return false;
}


static bool promptNeedsResearch(const std::string& request) {
	std::string raw = string::trim(request);
	if (raw.empty())
		return false;
	std::string lower = string::lowercase(raw);
	static const char* cues[] = {
		"style of", "inspired by", "in the style", "technique", "genre",
		"drone", "minimalis", "serialis", "baroque", "just intonation",
		"microton", "granular", "buchla", "spectral", "musique",
		"west coast", "synthesis", "polyrhythm", "atonal", "ambient", "intonation"
	};
	for (const char* cue : cues) {
		if (lower.find(cue) != std::string::npos)
			return true;
	}
	int names = 0;
	std::string token;
	auto flush = [&]() {
		if (token.size() >= 2 && !commandWord(token))
			names++;
		token.clear();
	};
	for (unsigned char c : lower) {
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			token.push_back((char) c);
		else
			flush();
	}
	flush();
	if (names >= 2)
		return true;
	std::string only;
	bool single = true;
	for (unsigned char c : lower) {
		if ((c >= 'a' && c <= 'z'))
			only.push_back((char) c);
		else if (c != ' ' && c != '\t')
			single = false;
		else if (!only.empty())
			break;
	}
	return single && only.size() >= 3 && !commandWord(only);
}


static bool promptWantsModules(const std::string& request) {
	std::string lower = string::lowercase(request);
	if (lower.find("module") != std::string::npos)
		return true;
	if (lower.find("add") == std::string::npos)
		return false;
	if (lower.find("cable") != std::string::npos)
		return false;
	return true;
}


static std::string permuteSystemPrompt(bool wantsModules, bool wantsResearch, bool hasUserRequest) {
	std::string text =
		"You are an expert modular synthesizer and video synthesizer engineer who edits a live VCV Rack patch. "
		"You operate in a multi-round loop of up to 5 rounds. "
		"In every round, return strictly one JSON object and no other text. ";
	if (wantsResearch) {
		text +=
			"The user request names a person, a style, or a technique. "
			"In round 1, the JSON object must have the key research before explanation. "
			"research is plain text in short sentences. "
			"Name the musical or visual ideas you will use. "
			"Then name the specific modules, routings, and parameters those ideas become. "
			"Do not call a search service. Write the research from your own knowledge. ";
	}
	text +=
		"Every JSON object must have the keys explanation, actions, and done. "
		"explanation is plain text in short sentences that explain this round. "
		"In research and explanation, do not use contractions, do not use -ing verb forms, and use only these modals: can, will, must. "
		"actions is an array of at most 16 objects per round (up to 36 total across all rounds). "
		"done is a boolean: set done to false if you want to inspect newly added modules or continue wiring in the next round, and true when the patch is complete. "
		"Each action object has the key op with one of these values: "
		"1) op \"addModule\": requires \"plugin\" and \"slug\" copied from the installed module list, plus an optional short \"ref\" alias string (for example \"osc1\"). "
		"After round execution, Rack reports the real assigned moduleId AND the exact input ports, output ports, and parameters (with ranges) of every newly added module! "
		"Therefore, when you add modules whose exact ports are not in the initial snapshot, add the modules first with \"done\": false, inspect the real ports Rack reports in the next message, and wire and tune them accurately in the next round. Do NOT guess unknown port names! "
		"2) op \"removeModule\": requires \"moduleId\" (do not remove Studio Engineer). "
		"3) op \"addCable\": requires \"outputModuleId\", \"output\", \"inputModuleId\", and \"input\". "
		"output and input must be a port id (integer) or exact port name copied from the snapshot or Rack's round report. "
		"If the target input port already has a cable, Rack automatically replaces that cable. "
		"4) op \"removeCable\": requires \"cableId\", OR (\"outputModuleId\", \"output\", \"inputModuleId\", \"input\"), OR (\"inputModuleId\", \"input\"). "
		"5) op \"setParam\": requires \"moduleId\", \"param\" (parameter id or exact label), and \"value\" (display value with no unit, or switch option name). "
		"You can reference newly added modules by their real moduleId from a previous round, by their \"ref\" alias, or by \"new\", \"new1\", \"new2\". "
		"When Rack reports a failed action in a round report, read the exact valid IDs and port/parameter lists Rack provides and fix the mistake in the next round. "
		"Never leave newly added modules unwired. ";
	if (hasUserRequest) {
		text +=
			"Be bold, substantial, and musically or visually complete! "
			"When the user asks to transform a patch, create an artist's style, or build a technique, do NOT make a timid single-knob tweak. "
			"Add multiple complementary installed modules (including VideoResearchUnit video modules when the patch uses video or the style is video art, or Fundamental/Core/other audio and modulation modules for audio), wire full modulation and signal chains end-to-end into the existing patch (such as VRU Display, mixers, colorizers, VCAs, filters, or Audio outputs), and tune multiple parameters meaningfully. ";
	}
	if (wantsModules) {
		text +=
			"The user explicitly asks for new modules. Add the needed modules in round 1 with \"done\": false, then wire and tune all of them completely in round 2 using their exact reported ports and parameters. ";
	}
	if (wantsResearch) {
		text +=
			"Example round 1: {\"research\":\"The work uses analog video feedback and multiple unsynchronized scan oscillators. Those ideas become an oscillator bank, a rasterizer, and cross-modulation into the video mixer.\",\"explanation\":\"Rack adds two video modules first so the next round can wire their exact ports.\",\"actions\":[{\"op\":\"addModule\",\"plugin\":\"VideoResearchUnit\",\"slug\":\"VRU23\",\"ref\":\"octo\"}],\"done\":false}";
	}
	else {
		text +=
			"Example: {\"explanation\":\"Rack connects the LFO to the filter cutoff and sets the rate.\",\"actions\":[{\"op\":\"addCable\",\"outputModuleId\":6,\"output\":0,\"inputModuleId\":4,\"input\":1},{\"op\":\"setParam\",\"moduleId\":6,\"param\":2,\"value\":0.4}],\"done\":true}";
	}
	return text;
}


static void presentResearch(ChatLine& line, const std::string& research, bool expect) {
	if (research.empty() && !expect)
		return;
	std::string detail = research.empty() ? "The response names no technique." : clipDetail(research);
	std::string full = research.empty() ? detail : redactKey(research);
	for (ChainStep& step : line.steps) {
		if (step.title != "Research.")
			continue;
		step.state = research.empty() ? STEP_FAIL : STEP_OK;
		step.detail = detail;
		step.fullDetail = full;
		step.open = true;
		return;
	}
	ChainStep step;
	step.state = research.empty() ? STEP_FAIL : STEP_OK;
	step.title = "Research.";
	step.detail = detail;
	step.fullDetail = full;
	step.open = true;
	int plan = (int) line.steps.size();
	for (int i = 0; i < (int) line.steps.size(); i++) {
		if (line.steps[i].title.find("plan") != std::string::npos) {
			plan = i;
			break;
		}
	}
	line.steps.insert(line.steps.begin() + plan, step);
}


// Drag API.
// viewportFullRows() counts full rack rows in the rack viewport. A partial row is dropped.
// maxRowSpan() is the drag limit. It is at least 8. It is larger when the viewport shows more full rows.
// RowSpanDrag is the bottom-edge handle. The drag snaps the height through setRowSpan.
// The span is an integer at modules[].data.rowSpan. One-row modules do not use this handle.


static bool rackViewportIsLive() {
	if (!APP->scene || !APP->scene->rackScroll)
		return false;
	float height = APP->scene->rackScroll->box.size.y;
	return std::isfinite(height) && height > 1.f && height < 1.0e6f;
}


static float rackViewportHeightPx() {
	float viewH = 0.f;
	if (rackViewportIsLive())
		viewH = APP->scene->rackScroll->box.size.y;
	else if (APP->window && APP->window->win) {
		int winH = 0;
		glfwGetWindowSize(APP->window->win, NULL, &winH);
		viewH = (float) winH;
		if (APP->scene && APP->scene->menuBar && !APP->window->isFullScreen()) {
			float menuH = APP->scene->menuBar->box.size.y;
			if (std::isfinite(menuH) && menuH > 0.f && menuH < viewH)
				viewH -= menuH;
		}
	}
	if (APP->scene && APP->scene->rackScroll) {
		Scrollbar* bar = APP->scene->rackScroll->horizontalScrollbar;
		if (bar && bar->isVisible()) {
			float barH = bar->box.size.y;
			if (std::isfinite(barH) && barH > 0.f && barH < viewH)
				viewH -= barH;
		}
	}
	if (!std::isfinite(viewH) || viewH < 0.f)
		return 0.f;
	return viewH;
}


static int viewportFullRows() {
	float zoom = 1.f;
	if (APP->scene && APP->scene->rackScroll) {
		zoom = APP->scene->rackScroll->getZoom();
		if (!(zoom > 0.f) || !std::isfinite(zoom))
			zoom = 1.f;
	}
	int rows = (int) std::floor((rackViewportHeightPx() / zoom) / RACK_GRID_HEIGHT);
	if (rows < 1)
		rows = 1;
	return rows;
}


static int maxRowSpan() {
	return std::max(8, viewportFullRows());
}


static GLFWcursor* rowSpanCursor = NULL;


static void setRowSpanCursor(bool resize) {
	if (!APP->window || !APP->window->win || APP->window->isCursorLocked())
		return;
	if (!resize) {
		glfwSetCursor(APP->window->win, NULL);
		return;
	}
	if (!rowSpanCursor)
		rowSpanCursor = glfwCreateStandardCursor(GLFW_VRESIZE_CURSOR);
	if (rowSpanCursor)
		glfwSetCursor(APP->window->win, rowSpanCursor);
}


static void scrollRackAtVerticalEdge() {
	if (!APP->scene || !APP->scene->rackScroll)
		return;
	RackScrollWidget* scroll = APP->scene->rackScroll;
	math::Vec pos = APP->scene->getMousePos().minus(scroll->box.pos);
	math::Rect viewport = scroll->getViewport(scroll->box.zeroPos());
	const float margin = 24.f;
	const float speed = 15.f;
	if (pos.y >= viewport.pos.y + viewport.size.y - margin)
		scroll->offset.y += speed;
	else if (pos.y <= viewport.pos.y + margin)
		scroll->offset.y -= speed;
}


struct StudioEngineerWidget;


struct RowSpanDrag : widget::OpaqueWidget {
	bool dragging = false;
	float cursorFromEdge = 0.f;
	math::Rect originalBox;
	int originalRows = 1;

	void step() override;
	void draw(const DrawArgs& args) override;
	void onDragStart(const DragStartEvent& e) override;
	void onDragMove(const DragMoveEvent& e) override;
	void onDragEnd(const DragEndEvent& e) override;
};


struct StudioEngineer : engine::Module {
	int rowSpan = 1;
	bool rowSpanSaved = false;

	StudioEngineer() {
		config(0, 0, 0, 0);
	}

	// modules[].data.rowSpan is the saved row count.
	json_t* dataToJson() override {
		if (!rowSpanSaved)
			return NULL;
		json_t* rootJ = json_object();
		json_object_set_new(rootJ, "rowSpan", json_integer(rowSpan));
		return rootJ;
	}

	void dataFromJson(json_t* rootJ) override {
		json_t* spanJ = json_object_get(rootJ, "rowSpan");
		if (!spanJ)
			return;
		int rows = (int) std::lround(json_number_value(spanJ));
		if (rows < 1)
			rows = 1;
		if (rows > 256)
			rows = 256;
		rowSpan = rows;
		rowSpanSaved = true;
	}
};


static const char* stepStateTag(StepState state) {
	switch (state) {
		case STEP_OK: return "ok";
		case STEP_FAIL: return "fail";
		case STEP_RUN: return "running";
		default: return "wait";
	}
}


static std::string indentLines(const std::string& text, const std::string& prefix) {
	std::string out;
	size_t start = 0;
	while (start <= text.size()) {
		size_t nl = text.find('\n', start);
		std::string line = (nl == std::string::npos) ? text.substr(start) : text.substr(start, nl - start);
		out += prefix + line + "\n";
		if (nl == std::string::npos)
			break;
		start = nl + 1;
	}
	return out;
}


struct StudioEngineerWidget : ModuleWidget {
	EngineerFace* face = NULL;
	WeakPtr<EngineerPanel> panel;
	std::shared_ptr<Job> job;
	PermuteRunState permuteRun;
	std::vector<ChatLine> lines;
	std::string promptText;
	std::string contextLine = "Context: the whole patch.";
	std::string previousChange;
	int contentRevision = 0;
	int variation = 1;
	bool permuteMode = true;
	bool busy = false;
	bool apiOk = false;
	bool expectResearch = false;
	bool edgeDrag = false;
	bool fixViewportSpan = false;
	double copiedUntil = 0.0;

	explicit StudioEngineerWidget(StudioEngineer* module) {
		setModule(module);
		box.size.x = PANEL_W;
		int rows = PANEL_ROWS;
		bool saved = false;
		if (module && module->rowSpanSaved) {
			rows = module->rowSpan;
			saved = true;
		}
		else if (module) {
			rows = viewportFullRows();
			fixViewportSpan = !rackViewportIsLive();
		}
		if (rows < 1)
			rows = 1;
		setRowSpan(rows);
		// A launch happens before the rack viewport has a size. Keep that span provisional.
		// The first live step stores it. A saved span is already final.
		if (module && !fixViewportSpan) {
			module->rowSpan = getRowSpan();
			module->rowSpanSaved = true;
			INFO("Studio Engineer widget height is %g px. The widget spans %d rows.", box.size.y, getRowSpan());
			if (saved)
				INFO("Studio Engineer restored the row span from module data.");
			else
				INFO("Studio Engineer set the row span from the full rows in the rack viewport.");
		}
		job = std::make_shared<Job>();
		face = new EngineerFace;
		addChild(face);
		bindFace(face);
		RowSpanDrag* edge = new RowSpanDrag;
		edge->box.pos = Vec(0.f, std::max(0.f, box.size.y - ROW_DRAG_H));
		edge->box.size = Vec(box.size.x, std::min(ROW_DRAG_H, box.size.y));
		addChild(edge);
	}

	~StudioEngineerWidget() {
		if (job) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->cancelled = true;
			job->cv.notify_all();
		}
		commitPermuteHistory();
		EngineerPanel* live = panel;
		if (!live)
			return;
		if (live->face)
			live->face->detach();
		live->requestDelete();
		panel.set(NULL);
	}

	void commitPermuteHistory() {
		if (!permuteRun.complex)
			return;
		if (permuteRun.complex->isEmpty() || !APP->history) {
			delete permuteRun.complex;
		}
		else {
			APP->history->push(permuteRun.complex);
		}
		permuteRun.complex = NULL;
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
		view->copiedUntil = &copiedUntil;
		view->contextLine = &contextLine;
		view->onSend = [this, view]() {
			if (view->prompt)
				promptText = view->prompt->text;
			send();
		};
		view->onMode = [this](bool permute) {
			permuteMode = permute;
		};
		view->onCopy = [this]() {
			copyTranscript();
		};
		view->onExpand = [this]() {
			togglePanel();
		};
		view->onToggle = [this](int line, int step) {
			toggleStep(line, step);
		};
	}

	std::string formatTranscriptForClipboard() const {
		if (lines.empty())
			return "";
		std::string out = "# Studio Engineer Transcript\n\n";
		int turn = 0;
		for (const ChatLine& line : lines) {
			if (line.user) {
				turn++;
				out += string::f("## Turn %d — User Prompt", turn);
				if (!line.mode.empty())
					out += " (" + line.mode + ")";
				out += "\n";
				if (!line.context.empty())
					out += line.context + "\n";
				out += "\n" + line.text + "\n\n";
				continue;
			}
			if (!line.chain) {
				out += line.text + "\n\n";
				continue;
			}
			std::string summary = line.summary.empty() ? "The request is in progress." : line.summary;
			out += string::f("### [%s] %s\n", stepStateTag(line.summaryState), summary.c_str());
			if (!line.mode.empty() || !line.context.empty()) {
				if (!line.mode.empty())
					out += "Mode: " + line.mode + "\n";
				if (!line.context.empty())
					out += line.context + "\n";
			}
			for (const ChainStep& step : line.steps) {
				out += string::f("- [%s] %s\n", stepStateTag(step.state), step.title.c_str());
				const std::string& body = !step.fullDetail.empty() ? step.fullDetail : step.detail;
				if (!body.empty())
					out += indentLines(string::trim(body), "  ");
			}
			if (!line.finalOutput.empty()) {
				out += "\n#### Final Output\n";
				out += string::trim(line.finalOutput) + "\n";
			}
			out += "\n";
		}
		return redactKey(out);
	}

	void copyTranscript() {
		if (!APP->window || !APP->window->win || lines.empty())
			return;
		std::string text = formatTranscriptForClipboard();
		if (text.empty())
			return;
		glfwSetClipboardString(APP->window->win, text.c_str());
		copiedUntil = system::getTime() + 1.5;
	}

	void clearPrompts() {
		promptText.clear();
		if (face && face->prompt)
			face->prompt->setExternalText("", true);
		EngineerPanel* live = panel;
		if (live && live->face && live->face->prompt)
			live->face->prompt->setExternalText("", true);
	}

	void openPanel() {
		if (panel || !APP->scene)
			return;
		EngineerPanel* live = new EngineerPanel;
		bindFace(live->face);
		if (live->face && live->face->prompt)
			live->face->prompt->setExternalText(promptText, true);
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

	void beginChain(const std::vector<int64_t>& ids, bool permute) {
		ChatLine line;
		line.chain = true;
		line.open = true;
		line.mode = permute ? "Permute" : "Analyze";
		line.context = contextSentence(ids);
		line.summary = "The request is in progress.";
		line.summaryState = STEP_RUN;
		ChainStep readStep;
		readStep.state = STEP_OK;
		readStep.title = "Rack read the context.";
		readStep.detail = line.context;
		readStep.open = true;
		ChainStep sendStep;
		sendStep.state = STEP_RUN;
		sendStep.title = "Rack sends the request.";
		line.steps.push_back(readStep);
		line.steps.push_back(sendStep);
		if (expectResearch) {
			ChainStep study;
			study.state = STEP_WAIT;
			study.title = "Research.";
			line.steps.push_back(study);
		}
		ChainStep planStep;
		planStep.state = STEP_WAIT;
		planStep.title = "Rack receives the plan.";
		line.steps.push_back(planStep);
		pushLine(line);
	}

	void markActiveSendDone(ChatLine& line) {
		for (int i = (int) line.steps.size() - 1; i >= 0; i--) {
			if (line.steps[i].state == STEP_RUN && line.steps[i].title.find("sends the request") != std::string::npos) {
				line.steps[i].state = STEP_OK;
				size_t pos = line.steps[i].title.find("sends the request");
				line.steps[i].title.replace(pos, 17, "sent the request");
				return;
			}
		}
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
			line.steps[1].fullDetail = detail;
			line.steps[1].open = true;
			if (line.steps.size() > 2)
				line.steps.resize(2);
		}
		else {
			markActiveSendDone(line);
			for (int i = (int) line.steps.size() - 1; i >= 0; i--) {
				if (line.steps[i].state == STEP_WAIT && line.steps[i].detail.empty())
					line.steps.erase(line.steps.begin() + i);
			}
			ChainStep failStep;
			failStep.state = STEP_FAIL;
			failStep.title = "The request failed.";
			failStep.detail = clipDetail(detail);
			failStep.fullDetail = detail;
			failStep.open = true;
			line.steps.push_back(failStep);
		}
		if (permuteRun.totalApplied > 0) {
			ChainStep undoStep;
			undoStep.state = STEP_OK;
			undoStep.title = "Undo restores the previous patch.";
			line.steps.push_back(undoStep);
			line.summary = "Rack stopped after partial changes.";
		}
		else {
			line.summary = "The request failed.";
		}
		line.summaryState = STEP_FAIL;
		line.open = true;
		contentRevision++;
	}

	void finishAnalyze(const std::string& text, const std::vector<int64_t>& ids) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markActiveSendDone(line);
		if (line.steps.size() >= 3) {
			line.steps[2].state = STEP_OK;
			line.steps[2].title = "Rack received the analysis.";
			line.steps[2].detail = clipDetail(text);
			line.steps[2].fullDetail = redactKey(text);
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
		line.finalOutput = redactKey(text);
		line.summary = "Rack completed the analysis.";
		line.summaryState = STEP_OK;
		line.open = true;
		contentRevision++;
	}

	void recordRoundInChain(const RoundResult& round) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markActiveSendDone(line);

		if (round.roundNumber == 1) {
			if (!round.research.empty() || permuteRun.expectResearch) {
				presentResearch(line, round.research, permuteRun.expectResearch);
				if (!round.research.empty())
					permuteRun.researchShown = true;
			}
			int plan = -1;
			for (int i = 0; i < (int) line.steps.size(); i++) {
				if (line.steps[i].title.find("plan") != std::string::npos) {
					plan = i;
					break;
				}
			}
			if (plan >= 0) {
				line.steps[plan].state = round.parseError ? STEP_FAIL : STEP_OK;
				line.steps[plan].title = "Rack received the plan.";
				line.steps[plan].detail = clipDetail(round.explanation);
				line.steps[plan].fullDetail = redactKey(round.explanation);
				line.steps[plan].open = !round.explanation.empty();
			}
		}
		else {
			if (!round.research.empty() && !permuteRun.researchShown) {
				presentResearch(line, round.research, false);
				permuteRun.researchShown = true;
			}
			ChainStep planStep;
			planStep.state = round.parseError ? STEP_FAIL : STEP_OK;
			planStep.title = string::f("Round %d: Rack received the plan.", round.roundNumber);
			planStep.detail = clipDetail(round.explanation);
			planStep.fullDetail = redactKey(round.explanation);
			planStep.open = !round.explanation.empty();
			line.steps.push_back(planStep);
		}

		for (const ChainStep& step : round.steps)
			line.steps.push_back(step);

		if (round.shouldContinue) {
			ChainStep nextStep;
			nextStep.state = STEP_OK;
			if (round.continueReason == "error")
				nextStep.title = string::f("Round %d: Rack retries after an error.", round.roundNumber + 1);
			else if (round.continueReason == "unwired")
				nextStep.title = string::f("Round %d: Rack continues to connect new modules.", round.roundNumber + 1);
			else
				nextStep.title = string::f("Round %d: Rack continues the plan.", round.roundNumber + 1);
			nextStep.detail = string::f("Rack sent round %d results back to the model.", round.roundNumber);
			nextStep.fullDetail = redactKey(round.feedbackForModel);
			nextStep.open = false;
			line.steps.push_back(nextStep);

			ChainStep sendNext;
			sendNext.state = STEP_RUN;
			sendNext.title = string::f("Round %d: Rack sends the request.", round.roundNumber + 1);
			line.steps.push_back(sendNext);
		}

		contentRevision++;
	}

	void finishPermuteRun() {
		commitPermuteHistory();
		if (!permuteRun.combinedSummary.empty())
			previousChange = permuteRun.combinedSummary;

		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markActiveSendDone(line);

		if (permuteRun.totalApplied > 0) {
			ChainStep undoStep;
			undoStep.state = STEP_OK;
			undoStep.title = "Undo restores the previous patch.";
			line.steps.push_back(undoStep);
			if (permuteRun.roundsCompleted > 1)
				line.summary = string::f("Rack changed the patch in %d rounds.", permuteRun.roundsCompleted);
			else
				line.summary = "Rack changed the patch.";
			line.summaryState = STEP_OK;
			line.finalOutput = string::trim(permuteRun.combinedSummary) + "\n\n" + signalMermaid(permuteRun.contextIds, permuteRun.addedIds);
		}
		else {
			line.summary = "No action changed the patch.";
			line.summaryState = permuteRun.totalFailures > 0 ? STEP_FAIL : STEP_OK;
			line.finalOutput = "No action changed the patch.\n\n" + signalMermaid(permuteRun.contextIds, permuteRun.addedIds);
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

		std::vector<int64_t> contextIds = getAnalysisContext();
		std::string ctxSentence = contextSentence(contextIds);
		expectResearch = permute && promptNeedsResearch(request);

		ChatLine user;
		user.user = true;
		user.mode = permute ? "Permute" : "Analyze";
		user.context = ctxSentence;
		user.text = userLine;
		pushLine(user);
		beginChain(contextIds, permute);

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
			if (request.empty()) {
				userPrompt = string::f("Variation: %d\nFocus: %s\nPrevious change: %s\n", thisVariation, variationFocus(thisVariation), previous.c_str()) + userPrompt;
			}
			else {
				userPrompt = string::f("Variation seed: %d\nPrevious change: %s\n", thisVariation, previous.c_str()) + userPrompt;
			}
			if (expectResearch)
				userPrompt = "Write the research field first in round 1. Name the musical or visual ideas. Then name the modules, routings, and parameters those ideas become.\n" + userPrompt;
			if (promptWantsModules(request))
				userPrompt = "Add all needed modules first (with done: false if you need Rack to report their exact ports). Then connect every new module and tune parameters in the next round.\n" + userPrompt;
		}

		std::string systemPrompt;
		if (permute) {
			systemPrompt = permuteSystemPrompt(promptWantsModules(request), expectResearch, !request.empty());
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

		permuteRun.reset();
		if (permute) {
			permuteRun.complex = new history::ComplexAction;
			permuteRun.complex->name = "permute patch";
			permuteRun.contextIds = contextIds;
			permuteRun.expectResearch = expectResearch;
			permuteRun.selfModuleId = module ? module->id : -1;
		}

		{
			std::lock_guard<std::mutex> lock(job->mutex);
			job->busy = true;
			job->cancelled = false;
			job->permute = permute;
			job->analyzeReady = false;
			job->analyzeOk = false;
			job->analyzeText.clear();
			job->activeRoundSending = 0;
			job->seenRoundSending = 0;
			job->hasPendingRound = false;
			job->roundExecuted = false;
			job->pendingRoundNumber = 0;
			job->pendingRoundText.clear();
			job->continueNextRound = false;
			job->nextUserFeedback.clear();
			job->permuteFinished = false;
			job->permuteFailed = false;
			job->permuteError.clear();
		}
		busy = true;
		std::shared_ptr<Job> jobRef = job;
		if (permute) {
			std::thread([jobRef, url, key, modelName, systemPrompt, userPrompt]() {
				runPermuteWorker(jobRef, url, key, modelName, systemPrompt, userPrompt);
			}).detach();
		}
		else {
			std::thread([jobRef, url, key, modelName, systemPrompt, userPrompt]() {
				runAnalyzeWorker(jobRef, url, key, modelName, systemPrompt, userPrompt);
			}).detach();
		}
	}

	void pollJob() {
		bool analyzeReady = false;
		bool analyzeOk = false;
		std::string analyzeText;

		bool hasPendingRound = false;
		int pendingRoundNumber = 0;
		std::string pendingRoundText;

		bool permuteFinished = false;
		bool permuteFailed = false;
		std::string permuteError;

		{
			std::lock_guard<std::mutex> lock(job->mutex);
			busy = job->busy;

			if (job->analyzeReady) {
				analyzeReady = true;
				analyzeOk = job->analyzeOk;
				analyzeText = job->analyzeText;
				job->analyzeReady = false;
			}
			else if (job->hasPendingRound) {
				hasPendingRound = true;
				pendingRoundNumber = job->pendingRoundNumber;
				pendingRoundText = job->pendingRoundText;
				job->hasPendingRound = false;
			}
			else if (job->permuteFailed) {
				permuteFailed = true;
				permuteError = job->permuteError;
				job->permuteFailed = false;
			}
			else if (job->permuteFinished) {
				permuteFinished = true;
				job->permuteFinished = false;
			}
		}

		if (analyzeReady) {
			analyzeText = redactKey(analyzeText);
			if (!analyzeOk) {
				failChain(analyzeText.empty() ? "The request failed." : analyzeText, true);
				return;
			}
			finishAnalyze(analyzeText, getAnalysisContext());
			return;
		}

		if (hasPendingRound) {
			bool continueNext = false;
			std::string nextFeedback;
			if (!onRack()) {
				commitPermuteHistory();
				failChain("The module is not on the rack.", true);
			}
			else {
				RoundResult round = executePermuteRound(redactKey(pendingRoundText), pendingRoundNumber, permuteRun);
				recordRoundInChain(round);
				continueNext = round.shouldContinue;
				nextFeedback = round.feedbackForModel;
			}
			{
				std::lock_guard<std::mutex> lock(job->mutex);
				job->continueNextRound = continueNext;
				job->nextUserFeedback = nextFeedback;
				job->roundExecuted = true;
				job->cv.notify_one();
			}
			return;
		}

		if (permuteFailed) {
			commitPermuteHistory();
			permuteError = redactKey(permuteError);
			failChain(permuteError.empty() ? "The request failed." : permuteError, true);
			return;
		}

		if (permuteFinished) {
			finishPermuteRun();
			return;
		}
	}

	void rememberSpan() {
		StudioEngineer* engineer = dynamic_cast<StudioEngineer*>(module);
		if (!engineer)
			return;
		engineer->rowSpan = getRowSpan();
		engineer->rowSpanSaved = true;
	}

	// moveIfBlocked slides the module when a larger span overlaps another module.
	// A drag passes false, so the span stays at the last height that fits.
	bool commitSpan(int rows, bool moveIfBlocked) {
		if (rows < 1)
			rows = 1;
		if (rows == getRowSpan())
			return true;
		float oldH = box.size.y;
		math::Vec oldPos = box.pos;
		bool grow = rows > getRowSpan();
		setRowSpan(rows);
		bool placed = onRack() && APP->scene && APP->scene->rack;
		if (placed) {
			bool fit = APP->scene->rack->requestModulePos(this, box.pos);
			if (!fit && grow) {
				if (!moveIfBlocked) {
					box.size.y = oldH;
					box.pos = oldPos;
					return false;
				}
				APP->scene->rack->setModulePosNearest(this, oldPos);
			}
		}
		rememberSpan();
		return true;
	}

	void dragSpanTo(int rows) {
		if (commitSpan(rows, false))
			return;
		int current = getRowSpan();
		if (rows == current)
			return;
		int dir = rows > current ? -1 : 1;
		for (int next = rows + dir; next != current; next += dir) {
			if (commitSpan(next, false))
				return;
		}
	}

	void applySavedSpan() {
		if (edgeDrag)
			return;
		StudioEngineer* engineer = dynamic_cast<StudioEngineer*>(module);
		if (!engineer || !engineer->rowSpanSaved)
			return;
		int rows = engineer->rowSpan;
		if (rows < 1)
			rows = 1;
		if (rows != getRowSpan())
			commitSpan(rows, true);
	}

	void step() override {
		if (fixViewportSpan && !edgeDrag && rackViewportIsLive()) {
			fixViewportSpan = false;
			int rows = viewportFullRows();
			if (rows != getRowSpan())
				commitSpan(rows, true);
			else
				rememberSpan();
			INFO("Studio Engineer widget height is %g px. The widget spans %d rows.", box.size.y, getRowSpan());
			INFO("Studio Engineer set the row span from the full rows in the rack viewport.");
		}
		applySavedSpan();
		contextLine = contextSentence(getAnalysisContext());
		apiOk = apiSettingsValid();
		if (job) {
			std::lock_guard<std::mutex> lock(job->mutex);
			busy = job->busy;
		}
		pollJob();
		if (face) {
			face->box.pos = Vec();
			float faceH = box.size.y - ROW_DRAG_H;
			if (faceH < 0.f)
				faceH = 0.f;
			face->box.size = Vec(box.size.x, faceH);
		}
		Widget::step();
	}

	void onHover(const HoverEvent& e) override {
		if (module && e.pos.y >= box.size.y - ROW_DRAG_H)
			setRowSpanCursor(true);
		else if (!edgeDrag)
			setRowSpanCursor(false);
		ModuleWidget::onHover(e);
	}

	void onLeave(const LeaveEvent& e) override {
		if (!edgeDrag)
			setRowSpanCursor(false);
		ModuleWidget::onLeave(e);
	}

	void draw(const DrawArgs& args) override {
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, NOTES_BG);
		nvgFill(args.vg);
		ModuleWidget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (APP->scene && APP->scene->rack && APP->scene->rack->isSelected(this)) {
			Widget::onButton(e);
			if (e.isConsumed())
				return;
		}
		ModuleWidget::onButton(e);
	}
};


void RowSpanDrag::step() {
	if (!parent)
		return;
	float h = ROW_DRAG_H;
	if (h > parent->box.size.y)
		h = parent->box.size.y;
	box.pos = Vec(0.f, parent->box.size.y - h);
	box.size = Vec(parent->box.size.x, h);
	OpaqueWidget::step();
}


void RowSpanDrag::draw(const DrawArgs& args) {
	NVGcolor color = TEXT_MUTED;
	color.a = 0.9f;
	float y = box.size.y - 1.f;
	nvgBeginPath(args.vg);
	nvgMoveTo(args.vg, 0.f, y);
	nvgLineTo(args.vg, box.size.x, y);
	nvgStrokeColor(args.vg, color);
	nvgStrokeWidth(args.vg, 2.f);
	nvgStroke(args.vg);
}


void RowSpanDrag::onDragStart(const DragStartEvent& e) {
	if (e.button != GLFW_MOUSE_BUTTON_LEFT)
		return;
	StudioEngineerWidget* mw = dynamic_cast<StudioEngineerWidget*>(getAncestorOfType<ModuleWidget>());
	if (!mw || !mw->getModule() || !APP->scene || !APP->scene->rack)
		return;
	dragging = true;
	mw->edgeDrag = true;
	mw->fixViewportSpan = false;
	mw->rememberSpan();
	originalBox = mw->box;
	originalRows = mw->getRowSpan();
	float edge = originalBox.pos.y + originalBox.size.y;
	cursorFromEdge = APP->scene->rack->getMousePos().y - edge;
	setRowSpanCursor(true);
}


void RowSpanDrag::onDragMove(const DragMoveEvent& e) {
	if (!dragging || e.button != GLFW_MOUSE_BUTTON_LEFT)
		return;
	StudioEngineerWidget* mw = dynamic_cast<StudioEngineerWidget*>(getAncestorOfType<ModuleWidget>());
	if (!mw || !APP->scene || !APP->scene->rack)
		return;
	scrollRackAtVerticalEdge();
	float newEdge = APP->scene->rack->getMousePos().y - cursorFromEdge;
	float height = newEdge - originalBox.pos.y;
	int rows = (int) std::round(height / RACK_GRID_HEIGHT);
	int limit = std::max(maxRowSpan(), originalRows);
	if (rows < 1)
		rows = 1;
	if (rows > limit)
		rows = limit;
	mw->dragSpanTo(rows);
	setRowSpanCursor(true);
}


void RowSpanDrag::onDragEnd(const DragEndEvent& e) {
	dragging = false;
	StudioEngineerWidget* mw = dynamic_cast<StudioEngineerWidget*>(getAncestorOfType<ModuleWidget>());
	if (mw)
		mw->edgeDrag = false;
	setRowSpanCursor(false);
	(void) e;
}


Model* modelStudioEngineer = createModel<StudioEngineer, StudioEngineerWidget>("StudioEngineer");
