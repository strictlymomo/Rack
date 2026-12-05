#include <algorithm>
#include <set>

#include <app/AnalysisContext.hpp>
#include <app/ModuleWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/Scene.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <helpers.hpp>
#include <plugin/Model.hpp>
#include <string.hpp>
#include <widget/event.hpp>
#include <window/Window.hpp>


namespace rack {
namespace app {


static std::vector<int64_t> contextIds;
static int64_t hoveredModuleId = -1;
static std::vector<ChatModuleRef> pendingChatModules;
static bool chatResetRequested = false;


static bool sameIds(std::vector<int64_t> a, std::vector<int64_t> b) {
	std::sort(a.begin(), a.end());
	std::sort(b.begin(), b.end());
	return a == b;
}


static std::vector<int64_t> idsFromWidgets(const std::vector<ModuleWidget*>& widgets) {
	std::vector<int64_t> ids;
	for (ModuleWidget* mw : widgets) {
		engine::Module* module = mw ? mw->getModule() : NULL;
		if (!module)
			continue;
		if (std::find(ids.begin(), ids.end(), module->id) == ids.end())
			ids.push_back(module->id);
	}
	return ids;
}


static std::vector<ModuleWidget*> selectedWidgets() {
	std::vector<ModuleWidget*> widgets;
	if (!APP->scene || !APP->scene->rack)
		return widgets;
	const std::set<ModuleWidget*>& selected = APP->scene->rack->getSelected();
	widgets.assign(selected.begin(), selected.end());
	std::sort(widgets.begin(), widgets.end(), [](ModuleWidget* a, ModuleWidget* b) {
		if (a->box.pos.y != b->box.pos.y)
			return a->box.pos.y < b->box.pos.y;
		return a->box.pos.x < b->box.pos.x;
	});
	return widgets;
}


static std::string moduleChatLabel(engine::Module* module) {
	if (!module || !module->model)
		return "module";
	std::string name = module->model->name.empty() ? module->model->slug : module->model->name;
	return name + " " + string::f("%lld", (long long) module->id);
}


static bool appendContextId(int64_t id) {
	if (id < 0)
		return false;
	if (std::find(contextIds.begin(), contextIds.end(), id) != contextIds.end())
		return false;
	contextIds.push_back(id);
	return true;
}


static void queueChatChip(int64_t id, const std::string& label) {
	for (const ChatModuleRef& pending : pendingChatModules) {
		if (pending.id == id)
			return;
	}
	ChatModuleRef ref;
	ref.id = id;
	ref.label = label;
	pendingChatModules.push_back(ref);
}


void setAnalysisContext(const std::vector<int64_t>& moduleIds) {
	contextIds.clear();
	for (int64_t id : moduleIds) {
		if (id < 0)
			continue;
		if (std::find(contextIds.begin(), contextIds.end(), id) != contextIds.end())
			continue;
		contextIds.push_back(id);
	}
}


std::vector<int64_t> getAnalysisContext() {
	if (!APP->engine)
		return contextIds;
	std::vector<int64_t> live;
	for (int64_t id : contextIds) {
		if (APP->engine->getModule(id))
			live.push_back(id);
	}
	contextIds.swap(live);
	return contextIds;
}


void clearAnalysisContext() {
	contextIds.clear();
}


void removeModuleFromAnalysisContext(int64_t moduleId) {
	contextIds.erase(std::remove(contextIds.begin(), contextIds.end(), moduleId), contextIds.end());
}


int addModulesToChat(const std::vector<int64_t>& moduleIds) {
	if (!APP->engine)
		return 0;
	int added = 0;
	for (int64_t id : moduleIds) {
		engine::Module* module = APP->engine->getModule(id);
		if (!module)
			continue;
		bool wasNew = appendContextId(id);
		queueChatChip(id, moduleChatLabel(module));
		if (wasNew)
			added++;
	}
	return added;
}


int addModuleToChat(ModuleWidget* moduleWidget) {
	if (!moduleWidget)
		return addSelectionToChat();
	if (APP->scene && APP->scene->rack && APP->scene->rack->isSelected(moduleWidget))
		return addSelectionToChat();
	engine::Module* module = moduleWidget->getModule();
	if (!module)
		return 0;
	std::vector<int64_t> ids;
	ids.push_back(module->id);
	return addModulesToChat(ids);
}


int addSelectionToChat() {
	return addModulesToChat(idsFromWidgets(selectedWidgets()));
}


std::vector<ChatModuleRef> takePendingChatModules() {
	std::vector<ChatModuleRef> out;
	out.swap(pendingChatModules);
	return out;
}


bool takeChatResetRequest() {
	bool out = chatResetRequested;
	chatResetRequested = false;
	return out;
}


bool isModuleInAnalysisContext(ModuleWidget* moduleWidget) {
	if (!moduleWidget || !moduleWidget->getModule())
		return false;
	int64_t id = moduleWidget->getModule()->id;
	std::vector<int64_t> ids = getAnalysisContext();
	return std::find(ids.begin(), ids.end(), id) != ids.end();
}


bool isSelectionTheAnalysisContext() {
	return sameIds(idsFromWidgets(selectedWidgets()), getAnalysisContext());
}


void setHoveredAnalysisModule(int64_t moduleId) {
	hoveredModuleId = moduleId;
}


int64_t getHoveredAnalysisModule() {
	if (hoveredModuleId >= 0 && APP->engine && !APP->engine->getModule(hoveredModuleId))
		hoveredModuleId = -1;
	return hoveredModuleId;
}


void clearHoveredAnalysisModule() {
	hoveredModuleId = -1;
}


int analysisContextKey() {
	return GLFW_KEY_A;
}


int analysisContextMods() {
	return RACK_MOD_CTRL | GLFW_MOD_ALT;
}


void appendAnalysisContextMenu(ui::Menu* menu, ModuleWidget* moduleWidget) {
	if (!menu)
		return;

	bool marked = moduleWidget ? isModuleInAnalysisContext(moduleWidget) : isSelectionTheAnalysisContext();
	std::string right = widget::getKeyCommandName(analysisContextKey(), analysisContextMods());
	if (marked)
		right += " " CHECKMARK_STRING;

	WeakPtr<ModuleWidget> weakModule = moduleWidget;
	bool useModule = moduleWidget != NULL;
	menu->addChild(createMenuItem("Add to Chat", right, [=]() {
		if (useModule) {
			if (!weakModule)
				return;
			addModuleToChat(weakModule);
			return;
		}
		addSelectionToChat();
	}));
	menu->addChild(createMenuItem("Reset chat context", "", [=]() {
		clearAnalysisContext();
		clearHoveredAnalysisModule();
		pendingChatModules.clear();
		chatResetRequested = true;
	}));
}


} // namespace app
} // namespace rack
