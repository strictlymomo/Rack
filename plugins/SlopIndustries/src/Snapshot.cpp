#include "Snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <set>

#include "Resolve.hpp"
#include "StudioEngineerTypes.hpp"


using namespace rack;

namespace studio_engineer {

static std::string normalizedHex(const NVGcolor& color) {
	return string::lowercase(color::toHexString(color));
}


static bool isLockedCableColor(const NVGcolor& color) {
	std::string locked = string::lowercase(string::trim(settings::lockedCableColor));
	if (locked.empty() || locked == "none")
		return false;
	return normalizedHex(color) == locked;
}


static bool likelyHighImpactParam(engine::ParamQuantity* pq) {
	if (!pq)
		return false;
	std::string key = compactKey(pq->getLabel() + " " + pq->name);
	static const char* cues[] = {
		"freq", "frequency", "pitch", "cutoff", "resonance", "q", "gain", "level",
		"mix", "rate", "speed", "depth", "amount", "index", "fm", "shape", "mode",
		"color", "hue", "saturation", "brightness", "contrast", "scale"
	};
	for (const char* cue : cues) {
		if (key.find(cue) != std::string::npos)
			return true;
	}
	float range = std::fabs(pq->getMaxValue() - pq->getMinValue());
	float delta = std::fabs(pq->getValue() - pq->getDefaultValue());
	return range > 0.f && delta > range * 0.12f;
}


static bool likelyNeutralAttenuverter(engine::ParamQuantity* pq) {
	if (!pq)
		return false;
	std::string key = compactKey(pq->getLabel() + " " + pq->name);
	if (key.find("atten") == std::string::npos && key.find("amount") == std::string::npos)
		return false;
	float minV = pq->getMinValue();
	float maxV = pq->getMaxValue();
	if (!(minV < 0.f && maxV > 0.f))
		return false;
	float range = std::fabs(maxV - minV);
	return range > 0.f && std::fabs(pq->getValue()) <= range * 0.04f;
}


static std::string paramHintText(engine::ParamQuantity* pq) {
	std::string out;
	// These tags steer the model toward knobs that matter and away from near-zero attenuverters.
	if (likelyHighImpactParam(pq))
		out += " [high-impact]";
	if (likelyNeutralAttenuverter(pq))
		out += " [near-neutral attenuverter]";
	return out;
}


static std::string trimTemplateNotes(std::string text) {
	text = string::trim(text);
	if (text.empty())
		return "";
	std::string lower = string::lowercase(text);
	if (lower == "notes" || lower == "patch notes")
		return "";
	return text;
}


std::string activeNotesRolePrompt() {
	if (!APP->engine)
		return "";
	std::vector<std::string> roles;
	for (int64_t id : APP->engine->getModuleIds()) {
		engine::Module* module = APP->engine->getModule(id);
		if (!module || !module->model || !module->model->plugin)
			continue;
		// Core/Notes text is the persistent "system" guidance for Sloppy Studio Engineer.
		if (module->model->plugin->slug != "Core" || module->model->slug != "Notes")
			continue;
		json_t* dataJ = module->dataToJson();
		std::string text;
		if (dataJ) {
			json_t* textJ = json_object_get(dataJ, "text");
			if (json_is_string(textJ))
				text = json_string_value(textJ);
			json_decref(dataJ);
		}
		if (text.empty()) {
			json_t* rootJ = module->toJson();
			if (rootJ) {
				json_t* nested = json_object_get(rootJ, "data");
				json_t* textJ = nested ? json_object_get(nested, "text") : NULL;
				if (!textJ)
					textJ = json_object_get(rootJ, "text");
				if (json_is_string(textJ))
					text = json_string_value(textJ);
				json_decref(rootJ);
			}
		}
		text = trimTemplateNotes(text);
		if (text.empty())
			continue;
		roles.push_back(text);
	}
	if (roles.empty())
		return "";
	std::string out = "Active Notes roles and guidance:\n";
	for (const std::string& role : roles) {
		out += "- ";
		for (char c : role) {
			out.push_back(c);
			if (c == '\n')
				out += "  ";
		}
		out += "\n";
	}
	return out;
}


std::string moduleTitle(engine::Module* module) {
	if (!module || !module->model)
		return "module";
	return module->model->name.empty() ? module->model->slug : module->model->name;
}


std::map<std::string, int> buildTitleCounts() {
	std::map<std::string, int> counts;
	if (!APP->engine)
		return counts;
	std::vector<int64_t> ids = APP->engine->getModuleIds();
	for (int64_t id : ids) {
		engine::Module* other = APP->engine->getModule(id);
		if (other)
			counts[moduleTitle(other)]++;
	}
	return counts;
}


std::string moduleLabel(engine::Module* module, const std::map<std::string, int>& titleCounts) {
	std::string name = moduleTitle(module);
	if (!module)
		return name;
	auto it = titleCounts.find(name);
	if (it != titleCounts.end() && it->second > 1)
		return name + " " + string::f("%lld", (long long) module->id);
	return name;
}


std::string moduleLabel(engine::Module* module) {
	std::string name = moduleTitle(module);
	if (!module || !APP->engine)
		return name;
	int count = 0;
	std::vector<int64_t> ids = APP->engine->getModuleIds();
	for (int64_t id : ids) {
		engine::Module* other = APP->engine->getModule(id);
		if (other && moduleTitle(other) == name) {
			if (++count > 1)
				return name + " " + string::f("%lld", (long long) module->id);
		}
	}
	return name;
}


std::string portName(engine::Module* module, bool input, int portId) {
	if (!module)
		return "?";
	const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
	if (portId >= 0 && portId < (int) infos.size() && infos[portId])
		return infos[portId]->getName();
	return string::f("id %d", portId);
}


std::string voltageText(engine::Port& port) {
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


std::string mermaidText(std::string text) {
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


std::string quoteName(std::string name) {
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


float paramDisplayFor(engine::ParamQuantity* pq, float v) {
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


std::string paramRangeText(engine::ParamQuantity* pq) {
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


std::string contextSentence(const std::vector<int64_t>& ids) {
	if (ids.empty() || !APP->engine)
		return "Context: the whole patch.";
	std::map<std::string, int> titleCounts = buildTitleCounts();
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
		line += moduleLabel(module, titleCounts);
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


std::string signalMermaid(const std::vector<int64_t>& contextIds, const std::vector<int64_t>& extraIds) {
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

	std::map<std::string, int> titleCounts = buildTitleCounts();
	std::string text = "```mermaid\nflowchart LR\n";
	std::vector<int64_t> ordered(nodes.begin(), nodes.end());
	std::sort(ordered.begin(), ordered.end());
	std::string contextClass;
	for (int64_t id : ordered) {
		engine::Module* module = APP->engine->getModule(id);
		if (!module)
			continue;
		text += string::f("  m%lld[\"%s\"]\n", (long long) id, mermaidText(moduleLabel(module, titleCounts)).c_str());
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


std::string describeSnapshot(const std::vector<int64_t>& contextIds) {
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
		// For focused context, keep direct neighbors so the agent can see where selected modules feed or receive.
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
		int outputShown = 0;
		if (module->outputInfos.empty()) {
			text += "None.\n";
		}
		else {
			for (int i = 0; i < (int) module->outputInfos.size(); i++) {
				if (!module->outputInfos[i] || !widget->getOutput(i))
					continue;
				text += string::f("id %d \"%s\"\n", i, quoteName(portName(module, false, i)).c_str());
				outputShown++;
			}
			if (!outputShown)
				text += "None.\n";
		}
		text += "Input ports. Copy the id or the name.\n";
		int inputShown = 0;
		if (module->inputInfos.empty()) {
			text += "None.\n";
		}
		else {
			for (int i = 0; i < (int) module->inputInfos.size(); i++) {
				if (!module->inputInfos[i] || !widget->getInput(i))
					continue;
				text += string::f("id %d \"%s\"\n", i, quoteName(portName(module, true, i)).c_str());
				inputShown++;
			}
			if (!inputShown)
				text += "None.\n";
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
					(paramRangeText(pq) + paramHintText(pq)).c_str());
				listed++;
			}
		}
	}

	text += "\nCables:\n";
	if (!string::trim(settings::lockedCableColor).empty())
		text += "Guardrail: the locked cable color is " + settings::lockedCableColor + ". The agent must not remove those cables or disconnect inputs that use them.\n";
	if (!string::trim(settings::agentCableColor).empty())
		text += "Guardrail: new agent cables use color " + settings::agentCableColor + ".\n";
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
			CableWidget* widget = APP->scene->rack->getCable(cable->id);
			if (widget) {
				text += string::f("  Color %s%s\n",
					color::toHexString(widget->color).c_str(),
					isLockedCableColor(widget->color) ? " [locked]" : "");
			}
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


std::vector<std::string> inspectedNames(const std::vector<int64_t>& ids) {
	std::vector<std::string> names;
	if (!APP->engine || !APP->scene || !APP->scene->rack)
		return names;
	std::map<std::string, int> titleCounts = buildTitleCounts();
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
				names.push_back(moduleLabel(module, titleCounts));
		}
	}
	else {
		for (int64_t id : ids) {
			engine::Module* module = APP->engine->getModule(id);
			if (module)
				names.push_back(moduleLabel(module, titleCounts));
		}
	}
	return names;
}


const char* variationFocus(int variation) {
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


bool promptNeedsResearch(const std::string& request) {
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


bool promptWantsModules(const std::string& request) {
	std::string lower = string::lowercase(request);
	if (lower.find("module") != std::string::npos)
		return true;
	if (lower.find("add") == std::string::npos)
		return false;
	if (lower.find("cable") != std::string::npos)
		return false;
	return true;
}


std::string permuteSystemPrompt(bool wantsModules, bool wantsResearch, bool hasUserRequest) {
	std::string roles = activeNotesRolePrompt();
	std::string text = string::f(
		"You are an expert modular synthesizer and video synthesizer engineer who edits a live VCV Rack patch. "
		"You operate in a multi-round loop of up to %d rounds. "
		"In every round, return strictly one JSON object and no other text. ",
		MAX_PERMUTE_ROUNDS);
	if (wantsResearch) {
		text +=
			"The user request names a person, a style, or a technique. "
			"In round 1, the JSON object must have the key research before explanation. "
			"research is plain text in short sentences. "
			"Name the musical or visual ideas you will use. "
			"Then name the specific modules, routings, and parameters those ideas become. "
			"Do not call a search service. Write the research from your own knowledge. ";
	}
	text += string::f(
		"Every JSON object must have the keys explanation, actions, and done. "
		"explanation is plain text in short sentences that explain this round. "
		"When explanation names a module that exists in the patch, write it as Name (module ID), for example VCO (module 12). "
		"In research and explanation, do not use contractions, do not use -ing verb forms, and use only these modals: can, will, must. "
		"actions is an array of at most %d objects per round (up to %d total across all rounds). "
		"done is a boolean: set done to false if you want to inspect newly added modules or continue wiring in the next round, and true when the patch is complete. "
		"Each action object has the key op with one of these values: "
		"1) op \"addModule\": requires \"plugin\" and \"slug\" copied from the installed module list, plus an optional short \"ref\" alias string (for example \"osc1\"). "
		"After round execution, Rack reports the real assigned moduleId AND the exact input ports, output ports, and parameters (with ranges) of every newly added module! "
		"Therefore, when you add modules whose exact ports are not in the initial snapshot, add the modules first with \"done\": false, inspect the real ports Rack reports in the next message, and wire and tune them accurately in the next round. Do NOT guess unknown port names! "
		"2) op \"removeModule\": requires \"moduleId\" (do not remove Sloppy Studio Engineer). "
		"3) op \"addCable\": requires \"outputModuleId\", \"output\", \"inputModuleId\", and \"input\". "
		"output and input must be a port id (integer) or exact port name copied from the snapshot or Rack's round report. "
		"If the target input port already has a cable, Rack automatically replaces that cable. "
		"4) op \"removeCable\": requires \"cableId\", OR (\"outputModuleId\", \"output\", \"inputModuleId\", \"input\"), OR (\"inputModuleId\", \"input\"). "
		"5) op \"setParam\": requires \"moduleId\", \"param\" (parameter id or exact label), and \"value\" (display value with no unit, or switch option name). "
		"You can reference newly added modules by their real moduleId from a previous round, by their \"ref\" alias, or by \"new\", \"new1\", \"new2\". "
		"When Rack reports a failed action in a round report, read the exact valid IDs and port/parameter lists Rack provides and fix the mistake in the next round. "
		"Never leave newly added modules unwired. "
		"Focus first on parameters tagged [high-impact]. "
		"If a parameter is tagged [near-neutral attenuverter], do not spend time on it unless the user asks. ",
		MAX_ACTIONS_PER_ROUND,
		MAX_TOTAL_ACTIONS);
	if (!roles.empty())
		text += roles;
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


std::string askSystemPrompt(bool hasUserRequest) {
	std::string roles = activeNotesRolePrompt();
	std::string text =
		"You are a knowledgeable modular synthesizer and video synthesizer engineer inside VCV Rack. "
		"The user message includes a live snapshot of the current rack (modules, ports, parameters, cables, voltages at one moment in time, and the installed module catalog). ";
	if (!roles.empty())
		text += roles;
	if (hasUserRequest) {
		text +=
			"Answer the user's question directly and thoroughly. "
			"Adapt your structure to fit the question: you can analyze signal flow, diagnose problems (silence, tuning, clipping, routing, missing triggers), explain module roles or synthesis concepts, compare approaches, or brainstorm creative patch ideas and variations. ";
	}
	else {
		text +=
			"Give a clear, thorough analysis of the patch. "
			"Trace the signal and modulation paths from sources through processors to audio or video outputs, highlight notable parameter settings, and point out interesting behaviors or potential issues (such as silent paths, missing triggers, unwired modules, or clipping). ";
	}
	text +=
		"When describing the current patch, stick strictly to the modules, cables, parameters, and voltages present in the snapshot. "
		"When you refer to a module that exists in the patch, write it as Name (module ID), for example VCO (module 12). "
		"When offering ideas, troubleshooting fixes, or creative directions, you can propose new connections, parameter adjustments, or modules from the installed module catalog, as long as you clearly label them as suggestions rather than current patch state. "
		"Write in clear, natural plain text (short paragraphs or plain bullet lists when helpful; avoid heavy Markdown tables or unnecessary code fences). "
		"Include a Mermaid diagram only if the user asks for one. "
		"Remember that snapshot voltages are a single instant in time. "
		"If the rack has no modules, say so.";
	return text;
}

} // namespace studio_engineer
