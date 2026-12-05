#include "Actions.hpp"

#include <algorithm>
#include <cmath>
#include <map>

#include <logger.hpp>

#include "LlmClient.hpp"
#include "Resolve.hpp"
#include "Snapshot.hpp"


using namespace rack;

namespace studio_engineer {

const char* continueReasonTag(ContinueReason reason) {
	switch (reason) {
		case CONTINUE_ERROR: return "error";
		case CONTINUE_UNWIRED: return "unwired";
		case CONTINUE_PLAN: return "plan";
		case CONTINUE_EMPTY: return "empty";
		case CONTINUE_NONE:
		default: return "none";
	}
}


const char* permuteStopReasonTag(PermuteStopReason reason) {
	switch (reason) {
		case PERMUTE_STOP_MODEL_DONE: return "model_done";
		case PERMUTE_STOP_ROUND_LIMIT: return "round_limit";
		case PERMUTE_STOP_ACTION_BUDGET: return "action_budget";
		case PERMUTE_STOP_CANCELLED: return "cancelled";
		case PERMUTE_STOP_API_FAILED: return "api_failed";
		case PERMUTE_STOP_NOT_ON_RACK: return "not_on_rack";
		case PERMUTE_STOP_NONE:
		default: return "none";
	}
}


std::string formatPermuteStopSummary(PermuteStopReason reason, int roundsCompleted, int totalApplied, int totalFailures) {
	std::string counts = string::f("%d round%s, %d action%s",
		roundsCompleted, roundsCompleted == 1 ? "" : "s",
		totalApplied, totalApplied == 1 ? "" : "s");
	if (totalFailures > 0)
		counts += string::f(", %d failure%s", totalFailures, totalFailures == 1 ? "" : "s");
	switch (reason) {
		case PERMUTE_STOP_MODEL_DONE:
			return string::f("Permute finished: model set done=true (%s).", counts.c_str());
		case PERMUTE_STOP_ROUND_LIMIT:
			return string::f("Permute stopped: round limit %d/%d (%s).",
				roundsCompleted, MAX_PERMUTE_ROUNDS, counts.c_str());
		case PERMUTE_STOP_ACTION_BUDGET:
			return string::f("Permute stopped: action budget %d/%d (%s).",
				totalApplied, MAX_TOTAL_ACTIONS, counts.c_str());
		case PERMUTE_STOP_CANCELLED:
			return string::f("Permute stopped: user cancelled (%s).", counts.c_str());
		case PERMUTE_STOP_API_FAILED:
			return string::f("Permute stopped: API request failed (%s).", counts.c_str());
		case PERMUTE_STOP_NOT_ON_RACK:
			return string::f("Permute stopped: module left the rack (%s).", counts.c_str());
		case PERMUTE_STOP_NONE:
		default:
			return string::f("Permute finished (%s).", counts.c_str());
	}
}


static std::string normalizedHex(const NVGcolor& color) {
	return string::lowercase(color::toHexString(color));
}


static std::string normalizedHex(const std::string& colorHex) {
	return string::lowercase(string::trim(colorHex));
}


static bool hasLockedCableColor() {
	std::string colorHex = normalizedHex(settings::lockedCableColor);
	return !colorHex.empty() && colorHex != "none";
}


static bool isLockedCableColor(const NVGcolor& color) {
	if (!hasLockedCableColor())
		return false;
	return normalizedHex(color) == normalizedHex(settings::lockedCableColor);
}


static bool isLockedCable(const CableWidget* widget) {
	return widget && isLockedCableColor(widget->color);
}


static NVGcolor agentCableColor() {
	std::string colorHex = normalizedHex(settings::agentCableColor);
	if (!colorHex.empty()) {
		try {
			return color::fromHexString(colorHex);
		}
		catch (...) {
		}
	}
	return APP->scene->rack->getNextCableColor();
}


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
	ModuleWidget* widget = APP->scene && APP->scene->rack ? APP->scene->rack->getModule(module->id) : NULL;
	std::string text;
	// Report only ports that Rack actually instantiated on the widget.
	auto list = [&](bool input) {
		text += input ? "Input ports:\n" : "Output ports:\n";
		const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
		int shown = 0;
		for (int i = 0; i < (int) infos.size(); i++) {
			if (!infos[i])
				continue;
			PortWidget* port = widget ? (input ? widget->getInput(i) : widget->getOutput(i)) : NULL;
			if (widget && !port)
				continue;
			text += string::f("  id %d \"%s\"\n", i, quoteName(portName(module, input, i)).c_str());
			if (++shown >= 48)
				break;
		}
		if (!shown) {
			text += "None.\n";
			return;
		}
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


static ActionOutcome makeFail(const std::string& title, const std::string& diag, const std::string& detail = "Rack skips this action.") {
	ActionOutcome out;
	out.ok = false;
	out.applied = false;
	out.title = title;
	out.detail = detail;
	out.diag = diag;
	return out;
}


static ActionOutcome makeApplied(const std::string& title, const std::string& diag, const std::string& detail = "", const std::string& fullDetail = "", const std::string& addedDetail = "") {
	ActionOutcome out;
	out.ok = true;
	out.applied = true;
	out.title = title;
	out.detail = detail;
	out.fullDetail = fullDetail;
	out.diag = diag;
	out.addedDetail = addedDetail;
	return out;
}


static ActionOutcome makeNote(const std::string& title, const std::string& diag, const std::string& detail = "") {
	ActionOutcome out;
	out.ok = true;
	out.applied = false;
	out.title = title;
	out.detail = detail;
	out.diag = diag;
	return out;
}


static ActionOutcome handleSetParam(json_t* actionJ, size_t index, PermuteRunState& run) {
	ModuleRef mref = parseModuleRef(jsonPick(actionJ, "moduleId", "module", "id"));
	engine::Module* module = resolveModule(mref, run);
	if (!module) {
		return makeFail("A module is missing.",
			string::f("Action %zu (setParam): module \"%s\" not found.\n%s", index, mref.raw.c_str(), activeModulesHint(run).c_str()));
	}
	json_t* paramJ = jsonPick(actionJ, "param", "paramId", "parameter");
	if (!paramJ)
		paramJ = json_object_get(actionJ, "name");
	std::string paramText = jsonTextValue(paramJ);
	int paramId = findParamId(module, paramText);
	if (paramId < 0 || paramId >= (int) module->paramQuantities.size() || !module->paramQuantities[paramId]) {
		std::string title = paramId == -2 ? "The parameter name is not unique." : "A parameter is missing.";
		return makeFail(title,
			string::f("Action %zu (setParam): module %lld (%s) has no unique parameter \"%s\".\n%s",
				index, (long long) module->id, moduleTitle(module).c_str(), paramText.c_str(), realParamLines(module).c_str()));
	}
	engine::ParamQuantity* pq = module->getParamQuantity(paramId);
	if (!pq) {
		return makeFail("A parameter is missing.",
			string::f("Action %zu (setParam): parameter id %d missing on module %lld (%s).\n%s",
				index, paramId, (long long) module->id, moduleTitle(module).c_str(), realParamLines(module).c_str()));
	}
	float oldValue = pq->getImmediateValue();
	std::string oldShown = pq->getDisplayValueString() + pq->getUnit();
	json_t* valueJ = jsonPick(actionJ, "value", "display", "text");
	if (!assignDisplayValue(pq, valueJ)) {
		return makeFail("A parameter value is missing.",
			string::f("Action %zu (setParam): missing or invalid value for module %lld (%s) param id %d \"%s\".\n%s",
				index, (long long) module->id, moduleTitle(module).c_str(), paramId, pq->getLabel().c_str(), realParamLines(module).c_str()));
	}
	float newValue = pq->getImmediateValue();
	std::string newShown = pq->getDisplayValueString() + pq->getUnit();
	float range = std::fabs(pq->getMaxValue() - pq->getMinValue());
	float tolerance = std::max(1e-5f, range * 1e-5f);
	std::string detail = "The old value is " + oldShown + ".\nThe new value is " + newShown + ".\n" + string::f("The parameter id is %d.", paramId);
	std::string label = pq->getLabel();
	if (std::fabs(newValue - oldValue) <= tolerance && oldShown == newShown) {
		return makeNote(
			"The " + moduleLabel(module) + " " + label + " stays at " + oldShown + ".",
			string::f("Action %zu (setParam): module %lld (%s) param %d \"%s\" stayed at %s (no change).",
				index, (long long) module->id, moduleTitle(module).c_str(), paramId, label.c_str(), oldShown.c_str()),
			detail);
	}
	history::ParamChange* change = new history::ParamChange;
	change->moduleId = module->id;
	change->paramId = paramId;
	change->oldValue = oldValue;
	change->newValue = newValue;
	run.complex->push(change);
	return makeApplied(
		"The " + moduleLabel(module) + " " + label + " changes from " + oldShown + " to " + newShown + ".",
		string::f("Action %zu (setParam): module %lld (%s) param %d \"%s\": %s -> %s.",
			index, (long long) module->id, moduleTitle(module).c_str(), paramId, label.c_str(), oldShown.c_str(), newShown.c_str()),
		detail);
}


static ActionOutcome handleAddCable(json_t* actionJ, size_t index, PermuteRunState& run) {
	json_t* outModuleJ = jsonPick(actionJ, "outputModuleId", "fromModule", "outputModule");
	if (!outModuleJ)
		outModuleJ = jsonPick(actionJ, "sourceModuleId", "sourceModule", "fromModuleId");
	json_t* inModuleJ = jsonPick(actionJ, "inputModuleId", "toModule", "inputModule");
	if (!inModuleJ)
		inModuleJ = jsonPick(actionJ, "destModuleId", "destinationModule", "toModuleId");
	ModuleRef outRef = parseModuleRef(outModuleJ);
	ModuleRef inRef = parseModuleRef(inModuleJ);
	engine::Module* outputModule = resolveModule(outRef, run);
	engine::Module* inputModule = resolveModule(inRef, run);
	if (!outputModule || !inputModule) {
		return makeFail("A module is missing.",
			string::f("Action %zu (addCable): module not found (outputModule=\"%s\", inputModule=\"%s\").\n%s",
				index, outRef.raw.c_str(), inRef.raw.c_str(), activeModulesHint(run).c_str()));
	}
	json_t* outPortJ = jsonPick(actionJ, "output", "outputPort", "from");
	if (!outPortJ)
		outPortJ = json_object_get(actionJ, "outputPortId");
	if (!outPortJ)
		outPortJ = jsonPick(actionJ, "source", "sourcePort", "fromPort");
	json_t* inPortJ = jsonPick(actionJ, "input", "inputPort", "to");
	if (!inPortJ)
		inPortJ = json_object_get(actionJ, "inputPortId");
	if (!inPortJ)
		inPortJ = jsonPick(actionJ, "dest", "destinationPort", "toPort");
	std::string outputLabel = jsonTextValue(outPortJ);
	std::string inputLabel = jsonTextValue(inPortJ);
	int outputId = findPortId(outputModule, false, outputLabel);
	int inputId = findPortId(inputModule, true, inputLabel);
	bool swappedDirection = false;
	// Models often swap source and destination labels. Try the inverse once before failing.
	if (outputId < 0 || inputId < 0) {
		int swappedOut = findPortId(outputModule, true, outputLabel);
		int swappedIn = findPortId(inputModule, false, inputLabel);
		if (swappedOut >= 0 && swappedIn >= 0) {
			std::swap(outputModule, inputModule);
			std::swap(outputLabel, inputLabel);
			outputId = swappedIn;
			inputId = swappedOut;
			swappedDirection = true;
		}
	}
	if (outputId < 0 || inputId < 0) {
		return makeFail("A port is missing.",
			string::f("Action %zu (addCable): port not found.\n%s",
				index, portMissDiagnostic(outputModule, outputLabel, outputId, inputModule, inputLabel, inputId).c_str()));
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
		return makeNote("The cable is already on the rack.",
			string::f("Action %zu (addCable): cable %lld:%d -> %lld:%d already exists.",
				index, (long long) outputModule->id, outputId, (long long) inputModule->id, inputId));
	}
	std::string replacedNote;
	for (CableWidget* oldCw : existingOnInput) {
		// The locked color means "preserve this musical decision" even if Rack could auto-replace it.
		if (isLockedCable(oldCw)) {
			engine::Cable* locked = oldCw->cable;
			return makeFail("The target input has a locked cable.",
				string::f("Action %zu (addCable): input %lld:%d already has a locked cable from %lld:%d with color %s.",
					index,
					(long long) inputModule->id, inputId,
					locked && locked->outputModule ? (long long) locked->outputModule->id : -1ll,
					locked ? locked->outputId : -1,
					settings::lockedCableColor.c_str()));
		}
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
		return makeFail("A port is missing.",
			string::f("Action %zu (addCable): Rack rejected cable widget for %lld:%d -> %lld:%d.\n%s",
				index, (long long) outputModule->id, outputId, (long long) inputModule->id, inputId,
				portMissDiagnostic(outputModule, outputLabel, -1, inputModule, inputLabel, -1).c_str()));
	}
	widget->color = agentCableColor();
	APP->scene->rack->addCable(widget);
	history::CableAdd* add = new history::CableAdd;
	add->setCable(widget);
	run.complex->push(add);
	std::string title = "A cable connects " + moduleLabel(outputModule) + " " + portName(outputModule, false, outputId) + " to " + moduleLabel(inputModule) + " " + portName(inputModule, true, inputId) + ".";
	std::string diag = string::f("Action %zu (addCable): connected %lld (%s) out %d \"%s\" -> %lld (%s) in %d \"%s\"%s.",
		index,
		(long long) outputModule->id, moduleTitle(outputModule).c_str(), outputId, portName(outputModule, false, outputId).c_str(),
		(long long) inputModule->id, moduleTitle(inputModule).c_str(), inputId, portName(inputModule, true, inputId).c_str(),
		existingOnInput.empty() ? "" : " (replaced existing input cable)");
	if (swappedDirection)
		diag += " The action recovered after the model swapped input and output directions.";
	return makeApplied(title, diag, string::trim(replacedNote));
}


static ActionOutcome handleRemoveCable(json_t* actionJ, size_t index, PermuteRunState& run) {
	CableWidget* found = NULL;
	json_t* cableIdJ = jsonPick(actionJ, "cableId", "cable", "id");
	if (cableIdJ && !jsonPick(actionJ, "outputModuleId", "fromModule", "inputModuleId")) {
		ModuleRef cref = parseModuleRef(cableIdJ);
		if (cref.valid && !cref.isNew && cref.alias.empty())
			found = APP->scene->rack->getCable(cref.id);
	}
	if (!found) {
		json_t* outModuleJ = jsonPick(actionJ, "outputModuleId", "fromModule", "outputModule");
		if (!outModuleJ)
			outModuleJ = jsonPick(actionJ, "sourceModuleId", "sourceModule", "fromModuleId");
		json_t* inModuleJ = jsonPick(actionJ, "inputModuleId", "toModule", "inputModule");
		if (!inModuleJ)
			inModuleJ = jsonPick(actionJ, "destModuleId", "destinationModule", "toModuleId");
		ModuleRef outRef = parseModuleRef(outModuleJ);
		ModuleRef inRef = parseModuleRef(inModuleJ);
		engine::Module* outputModule = outRef.valid ? resolveModule(outRef, run) : NULL;
		engine::Module* inputModule = inRef.valid ? resolveModule(inRef, run) : NULL;
		if (!inputModule) {
			return makeFail("A module is missing.",
				string::f("Action %zu (removeCable): module not found (outputModule=\"%s\", inputModule=\"%s\").\n%s",
					index, outRef.raw.c_str(), inRef.raw.c_str(), activeModulesHint(run).c_str()));
		}
		json_t* inPortJ = jsonPick(actionJ, "input", "inputPort", "to");
		if (!inPortJ)
			inPortJ = json_object_get(actionJ, "inputPortId");
		if (!inPortJ)
			inPortJ = jsonPick(actionJ, "dest", "destinationPort", "toPort");
		std::string inputLabel = jsonTextValue(inPortJ);
		int inputId = findPortId(inputModule, true, inputLabel);
		int outputId = -1;
		std::string outputLabel;
		if (outputModule) {
			json_t* outPortJ = jsonPick(actionJ, "output", "outputPort", "from");
			if (!outPortJ)
				outPortJ = json_object_get(actionJ, "outputPortId");
			if (!outPortJ)
				outPortJ = jsonPick(actionJ, "source", "sourcePort", "fromPort");
			outputLabel = jsonTextValue(outPortJ);
			outputId = findPortId(outputModule, false, outputLabel);
		}
		if (inputId < 0 || (outputModule && outputId < 0)) {
			return makeFail("A port is missing.",
				string::f("Action %zu (removeCable): port not found.\n%s",
					index, portMissDiagnostic(outputModule, outputLabel, outputId, inputModule, inputLabel, inputId).c_str()));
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
		return makeFail("The cable is missing.",
			string::f("Action %zu (removeCable): matching cable not found on the rack.", index));
	}
	if (isLockedCable(found)) {
		return makeFail("The cable is locked.",
			string::f("Action %zu (removeCable): cable %lld is locked by cable color %s.",
				index,
				(long long) found->cable->id,
				settings::lockedCableColor.c_str()));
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
	return makeApplied(sentence,
		string::f("Action %zu (removeCable): disconnected %lld:%d -> %lld:%d.",
			index, (long long) om->id, oid, (long long) im->id, iid));
}


static ActionOutcome handleAddModule(json_t* actionJ, size_t index, PermuteRunState& run) {
	json_t* slugJ = jsonPick(actionJ, "slug", "model", "module");
	json_t* pluginJ = jsonPick(actionJ, "plugin", "pluginSlug", "brand");
	json_t* refJ = jsonPick(actionJ, "ref", "alias", "id");
	std::string refAlias = json_is_string(refJ) ? string::trim(json_string_value(refJ)) : "";
	std::string wantSlug = json_is_string(slugJ) ? string::trim(json_string_value(slugJ)) : "";
	std::string pluginSlug = json_is_string(pluginJ) ? string::trim(json_string_value(pluginJ)) : "";
	if (wantSlug.empty()) {
		return makeFail("The module is not installed.",
			string::f("Action %zu (addModule): missing \"slug\" field.", index));
	}
	plugin::Model* model = findInstalledModel(pluginSlug, wantSlug);
	if (!model) {
		std::string hint = matchingInstalledModelsHint(pluginSlug, wantSlug);
		return makeFail("The module is not installed.",
			string::f("Action %zu (addModule): model plugin=\"%s\" slug=\"%s\" is not installed.\n%s",
				index, pluginSlug.c_str(), wantSlug.c_str(), hint.c_str()));
	}
	engine::Module* module = model->createModule();
	if (!module) {
		return makeFail("The module is not installed.",
			string::f("Action %zu (addModule): failed to instantiate %s/%s.", index, pluginSlug.c_str(), wantSlug.c_str()));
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
		return makeFail("The module is not installed.",
			string::f("Action %zu (addModule): failed to create widget for %s/%s.", index, pluginSlug.c_str(), wantSlug.c_str()));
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
	std::string diag = string::f("Action %zu (addModule): added %s as moduleId %lld%s.",
		index, moduleTitle(module).c_str(), (long long) module->id,
		refAlias.empty() ? "" : string::f(" (ref=\"%s\")", refAlias.c_str()).c_str());
	return makeApplied(title, diag, brief, inspect, inspect);
}


static ActionOutcome handleRemoveModule(json_t* actionJ, size_t index, PermuteRunState& run) {
	ModuleRef mref = parseModuleRef(jsonPick(actionJ, "moduleId", "module", "id"));
	engine::Module* module = resolveModule(mref, run);
	if (!module) {
		return makeFail("A module is missing.",
			string::f("Action %zu (removeModule): module \"%s\" not found.\n%s", index, mref.raw.c_str(), activeModulesHint(run).c_str()));
	}
	if (module->id == run.selfModuleId) {
		return makeFail("Sloppy Studio Engineer must not remove itself.",
			string::f("Action %zu (removeModule): Sloppy Studio Engineer (moduleId %lld) must not remove itself.", index, (long long) module->id));
	}
	ModuleWidget* mw = APP->scene->rack->getModule(module->id);
	if (!mw) {
		return makeFail("A module is missing.",
			string::f("Action %zu (removeModule): module widget %lld not found.", index, (long long) module->id));
	}
	int64_t removedId = module->id;
	std::string removedName = moduleLabel(module);
	std::vector<CableWidget*> attached;
	for (CableWidget* cw : APP->scene->rack->getCompleteCables()) {
		engine::Cable* c = cw ? cw->cable : NULL;
		if (!c)
			continue;
		if (c->outputModule == module || c->inputModule == module) {
			if (isLockedCable(cw)) {
				return makeFail("The module has a locked cable.",
					string::f("Action %zu (removeModule): moduleId %lld (%s) is attached to locked cable %lld with color %s.",
						index,
						(long long) module->id,
						moduleLabel(module).c_str(),
						(long long) c->id,
						settings::lockedCableColor.c_str()));
			}
			attached.push_back(cw);
		}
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
	return makeApplied("Rack removes the module " + removedName + ".",
		string::f("Action %zu (removeModule): removed moduleId %lld (%s) and %zu attached cables.",
			index, (long long) removedId, removedName.c_str(), attached.size()));
}


using ActionHandler = ActionOutcome (*)(json_t* actionJ, size_t index, PermuteRunState& run);


static const std::map<std::string, ActionHandler>& actionDispatchMap() {
	static const std::map<std::string, ActionHandler> handlers = {
		{"setparam", handleSetParam},
		{"param", handleSetParam},
		{"addcable", handleAddCable},
		{"connect", handleAddCable},
		{"cable", handleAddCable},
		{"removecable", handleRemoveCable},
		{"disconnect", handleRemoveCable},
		{"addmodule", handleAddModule},
		{"module", handleAddModule},
		{"removemodule", handleRemoveModule},
		{"deletemodule", handleRemoveModule}
	};
	return handlers;
}


static void pushRoundFail(RoundResult& result, const std::string& title, const std::string& uiDetail, const std::string& modelDiag) {
	result.failedCount++;
	ChainStep step;
	step.state = STEP_FAIL;
	step.kind = STEP_KIND_ACTION;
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
	step.kind = STEP_KIND_ACTION;
	step.title = title;
	step.detail = uiDetail;
	step.fullDetail = fullDetail;
	step.open = false;
	result.steps.push_back(step);
}


static void pushRoundNote(RoundResult& result, const std::string& title, const std::string& uiDetail = "", const std::string& fullDetail = "") {
	ChainStep step;
	step.state = STEP_OK;
	step.kind = STEP_KIND_ACTION;
	step.title = title;
	step.detail = uiDetail;
	step.fullDetail = fullDetail;
	step.open = false;
	result.steps.push_back(step);
}


static ActionOutcome dispatchAction(json_t* actionJ, size_t index, PermuteRunState& run) {
	if (!json_is_object(actionJ)) {
		return makeFail("One action is not valid.",
			string::f("Action %zu: not a JSON object.", index));
	}
	json_t* opJ = jsonPick(actionJ, "op", "type", "action");
	if (!json_is_string(opJ)) {
		return makeFail("One action is not valid.",
			string::f("Action %zu: missing \"op\" field.", index));
	}
	std::string op = string::lowercase(json_string_value(opJ));
	op.erase(std::remove(op.begin(), op.end(), '_'), op.end());
	op.erase(std::remove(op.begin(), op.end(), '-'), op.end());
	op.erase(std::remove(op.begin(), op.end(), ' '), op.end());

	const auto& handlers = actionDispatchMap();
	auto it = handlers.find(op);
	if (it == handlers.end()) {
		return makeFail("One action is not valid.",
			string::f("Action %zu: unknown op \"%s\". Valid ops: addModule, removeModule, addCable, removeCable, setParam.", index, op.c_str()));
	}
	try {
		return it->second(actionJ, index, run);
	}
	catch (Exception& ex) {
		return makeFail("One action is not valid.",
			string::f("Action %zu: exception %s.", index, ex.what()));
	}
}


RoundResult executePermuteRound(const std::string& modelText, int roundNumber, PermuteRunState& run) {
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
		result.wantedContinue = roundNumber < MAX_PERMUTE_ROUNDS;
		result.shouldContinue = result.wantedContinue;
		result.continueReason = CONTINUE_ERROR;
		if (!result.shouldContinue) {
			result.stopReason = (run.totalApplied >= MAX_TOTAL_ACTIONS)
				? PERMUTE_STOP_ACTION_BUDGET
				: PERMUTE_STOP_ROUND_LIMIT;
		}
		run.totalFailures++;
		INFO("Permute round %d: done=false parse_error=1 applied=%d fail=%d continue=%s stop=%s",
			roundNumber, run.totalApplied, result.failedCount,
			continueReasonTag(result.continueReason),
			permuteStopReasonTag(result.stopReason));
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
		result.wantedContinue = roundNumber < MAX_PERMUTE_ROUNDS && run.totalApplied < MAX_TOTAL_ACTIONS;
		result.shouldContinue = result.wantedContinue;
		result.continueReason = CONTINUE_ERROR;
		if (!result.shouldContinue) {
			result.stopReason = (run.totalApplied >= MAX_TOTAL_ACTIONS)
				? PERMUTE_STOP_ACTION_BUDGET
				: PERMUTE_STOP_ROUND_LIMIT;
		}
		run.totalFailures++;
		INFO("Permute round %d: done=false missing_actions=1 applied=%d fail=%d continue=%s stop=%s",
			roundNumber, run.totalApplied, result.failedCount,
			continueReasonTag(result.continueReason),
			permuteStopReasonTag(result.stopReason));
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
		ActionOutcome outcome = dispatchAction(json_array_get(actionsJ, i), i, run);
		if (!outcome.ok) {
			std::string uiDetail = outcome.detail.empty() ? "Rack skips this action." : outcome.detail;
			pushRoundFail(result, outcome.title, uiDetail, outcome.diag);
			failLog += "- " + outcome.diag + "\n";
		}
		else if (outcome.applied) {
			pushRoundOk(result, run, outcome.title, outcome.detail, outcome.fullDetail);
			if (!outcome.diag.empty())
				okLog += "- " + outcome.diag + "\n";
			if (!outcome.addedDetail.empty())
				addedDetails += outcome.addedDetail + "\n";
			result.appliedCount++;
			run.totalApplied++;
		}
		else {
			pushRoundNote(result, outcome.title, outcome.detail, outcome.fullDetail);
			if (!outcome.diag.empty())
				okLog += "- " + outcome.diag + "\n";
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

	bool wantsAnotherRound = false;
	if (result.failedCount > 0) {
		wantsAnotherRound = true;
		result.continueReason = CONTINUE_ERROR;
		feedback += "\nNext step: fix every failed action using the exact moduleIds, port ids/names, and parameter ids/labels shown above, finish any remaining wiring or tuning, and set \"done\": true when finished.\n";
	}
	else if (result.hasUnwiredAddedModules) {
		wantsAnotherRound = true;
		result.continueReason = CONTINUE_UNWIRED;
		feedback += "\nNext step: connect the unwired newly added modules into the existing signal chain using their exact port ids/names above, tune their parameters meaningfully, and set \"done\": true when finished.\n";
	}
	else if (!result.modelDone) {
		wantsAnotherRound = true;
		result.continueReason = CONTINUE_PLAN;
		feedback += "\nNext step: continue your plan with the next actions and set \"done\": true when finished.\n";
	}
	else if (result.appliedCount == 0 && run.totalApplied == 0) {
		wantsAnotherRound = true;
		result.continueReason = CONTINUE_EMPTY;
		feedback += "\nZero changes took effect. Produce concrete addModule, addCable, removeCable, or setParam actions using exact IDs from the snapshot, and set \"done\": true when finished.\n";
	}

	result.wantedContinue = wantsAnotherRound;
	bool underRoundLimit = roundNumber < MAX_PERMUTE_ROUNDS;
	bool underActionBudget = run.totalApplied < MAX_TOTAL_ACTIONS;
	bool canContinue = underRoundLimit && underActionBudget;
	result.shouldContinue = wantsAnotherRound && canContinue;

	if (!result.shouldContinue) {
		if (wantsAnotherRound && !underRoundLimit)
			result.stopReason = PERMUTE_STOP_ROUND_LIMIT;
		else if (wantsAnotherRound && !underActionBudget)
			result.stopReason = PERMUTE_STOP_ACTION_BUDGET;
		else
			result.stopReason = PERMUTE_STOP_MODEL_DONE;
		if (wantsAnotherRound && !canContinue) {
			feedback += string::f(
				"\nStop: Rack hit the %s (%d/%d rounds, %d/%d actions). The model still wanted another round (%s).\n",
				result.stopReason == PERMUTE_STOP_ACTION_BUDGET ? "action budget" : "round limit",
				roundNumber, MAX_PERMUTE_ROUNDS,
				run.totalApplied, MAX_TOTAL_ACTIONS,
				continueReasonTag(result.continueReason));
		}
	}

	result.feedbackForModel = feedback;
	INFO("Permute round %d: done=%s applied=%d fail=%d continue=%s wanted=%s stop=%s",
		roundNumber,
		result.modelDone ? "true" : "false",
		result.appliedCount,
		result.failedCount,
		result.shouldContinue ? continueReasonTag(result.continueReason) : "no",
		result.wantedContinue ? continueReasonTag(result.continueReason) : "no",
		permuteStopReasonTag(result.stopReason));
	return result;
}

} // namespace studio_engineer
