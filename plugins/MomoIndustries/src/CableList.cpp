#include <algorithm>
#include <map>
#include <set>
#include <vector>

#include <rack.hpp>


using namespace rack;


static const float PANEL_W = 40.f * RACK_GRID_WIDTH;
static const float ROW_H = 22.f;
static const float TABLE_TOP = 72.f;
static const float COL_X[6] = {10.f, 40.f, 168.f, 248.f, 376.f, 456.f};
static const float COL_W[6] = {28.f, 122.f, 74.f, 122.f, 74.f, 112.f};
static const char* COL_LABEL[6] = {"#", "Source", "Out", "Destination", "In", "Voltage"};


static const NVGcolor COL_BG = nvgRGB(0x18, 0x18, 0x1b);
static const NVGcolor COL_INSET = nvgRGB(0x09, 0x09, 0x0b);
static const NVGcolor COL_RAISED = nvgRGB(0x27, 0x27, 0x2a);
static const NVGcolor COL_BORDER = nvgRGB(0x3f, 0x3f, 0x46);
static const NVGcolor COL_FG = nvgRGB(0xfa, 0xfa, 0xfa);
static const NVGcolor COL_MUTED = nvgRGB(0xa1, 0xa1, 0xaa);
static const NVGcolor COL_DIM = nvgRGB(0x71, 0x71, 0x7a);


static int uiFontId() {
	if (!APP->window || !APP->window->uiFont)
		return -1;
	return APP->window->uiFont->handle;
}


static std::string moduleTitle(engine::Module* module) {
	if (!module || !module->model)
		return "module";
	return module->model->name.empty() ? module->model->slug : module->model->name;
}


static std::string portName(engine::Module* module, bool input, int portId) {
	if (!module || portId < 0)
		return "?";
	const std::vector<engine::PortInfo*>& infos = input ? module->inputInfos : module->outputInfos;
	if (portId < (int) infos.size() && infos[portId] && !infos[portId]->name.empty())
		return infos[portId]->name;
	return string::f("%d", portId + 1);
}


static std::string voltageText(engine::Module* module, int portId) {
	if (!module || portId < 0 || portId >= (int) module->outputs.size())
		return "no voltage";
	engine::Port& port = module->outputs[portId];
	int channels = port.getChannels();
	if (channels <= 0)
		return "no voltage";
	if (channels == 1)
		return string::f("%.3f V", port.getVoltage(0));
	return string::f("%.3f V x%d", port.getVoltage(0), channels);
}


static void modulePos(engine::Module* module, float* x, float* y) {
	*x = 0.f;
	*y = 0.f;
	if (!module || !APP->scene || !APP->scene->rack)
		return;
	ModuleWidget* mw = APP->scene->rack->getModule(module->id);
	if (!mw)
		return;
	*x = mw->box.pos.x;
	*y = mw->box.pos.y;
}


struct CableRow {
	int64_t sourceId = -1;
	int64_t cableId = -1;
	int64_t outputModuleId = -1;
	int outputId = -1;
	int64_t inputModuleId = -1;
	int inputId = -1;
	std::string index;
	std::string source;
	std::string sourcePort;
	std::string dest;
	std::string destPort;
	std::string voltage;
	NVGcolor color = nvgRGBA(0, 0, 0, 0);
	bool hasColor = false;
	bool groupStart = true;
};


struct FlowCable {
	int64_t cableId = -1;
	int64_t outputModuleId = -1;
	int outputId = -1;
	int64_t inputModuleId = -1;
	int inputId = -1;
	engine::Module* outputModule = NULL;
	engine::Module* inputModule = NULL;
};


static float cableLuma(NVGcolor color) {
	return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
}


static NVGcolor textForCable(NVGcolor color) {
	if (cableLuma(color) >= 0.62f)
		return nvgRGB(0x18, 0x18, 0x1b);
	return COL_FG;
}


static CableWidget* findCableWidget(int64_t cableId, int64_t outputModuleId, int outputId, int64_t inputModuleId, int inputId) {
	if (!APP->scene || !APP->scene->rack)
		return NULL;
	if (cableId >= 0) {
		CableWidget* widget = APP->scene->rack->getCable(cableId);
		if (widget)
			return widget;
	}
	for (CableWidget* candidate : APP->scene->rack->getCompleteCables()) {
		engine::Cable* cable = candidate->cable;
		if (!cable || !cable->outputModule || !cable->inputModule)
			continue;
		if (cable->outputModule->id == outputModuleId && cable->outputId == outputId
			&& cable->inputModule->id == inputModuleId && cable->inputId == inputId)
			return candidate;
	}
	return NULL;
}


static void zoomToCable(const CableRow& row) {
	if (!APP->scene || !APP->scene->rackScroll)
		return;
	CableWidget* widget = findCableWidget(row.cableId, row.outputModuleId, row.outputId, row.inputModuleId, row.inputId);
	if (!widget || !widget->isComplete())
		return;
	math::Vec outputPos = widget->getOutputPos();
	math::Vec inputPos = widget->getInputPos();
	if (!outputPos.isFinite() || !inputPos.isFinite())
		return;

	float dist = outputPos.minus(inputPos).norm();
	math::Vec slump = outputPos.plus(inputPos).div(2.f);
	slump.y += (1.f - settings::cableTension) * (150.f + dist);

	math::Rect bound = math::Rect::fromCorners(outputPos, inputPos);
	bound = bound.expand(math::Rect(slump, math::Vec()));
	// zoomToBound adds 24 px and does not limit zoom.
	// A short cable needs a minimum span so the scroll step keeps the cable on screen.
	math::Vec view = APP->scene->rackScroll->box.size;
	const float maxZoom = 4.f;
	float minW = std::max(1.f, view.x / maxZoom - 48.f);
	float minH = std::max(1.f, view.y / maxZoom - 48.f);
	if (bound.size.x < minW) {
		bound.pos.x -= (minW - bound.size.x) * 0.5f;
		bound.size.x = minW;
	}
	if (bound.size.y < minH) {
		bound.pos.y -= (minH - bound.size.y) * 0.5f;
		bound.size.y = minH;
	}
	APP->scene->rackScroll->zoomToBound(bound);
}


static void drawCell(NVGcontext* vg, float x, float y, float w, float h, const std::string& text, int align, NVGcolor color) {
	if (text.empty())
		return;
	nvgSave(vg);
	nvgIntersectScissor(vg, x, y, w, h);
	nvgFillColor(vg, color);
	nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
	float tx = (align == NVG_ALIGN_RIGHT) ? x + w - 4.f : x + 4.f;
	nvgText(vg, tx, y + h * 0.5f, text.c_str(), NULL);
	nvgRestore(vg);
}


struct CableTable : widget::Widget {
	std::vector<CableRow> rows;

	void refresh() {
		rows.clear();
		ModuleWidget* owner = getAncestorOfType<ModuleWidget>();
		if (!owner || !owner->module || !APP->engine)
			return;

		std::vector<FlowCable> cables;
		std::map<int64_t, engine::Module*> modules;
		std::map<int64_t, std::set<int64_t>> next;
		std::map<int64_t, int> indegree;

		for (int64_t cableId : APP->engine->getCableIds()) {
			engine::Cable* cable = APP->engine->getCable(cableId);
			if (!cable || !cable->outputModule || !cable->inputModule)
				continue;
			FlowCable row;
			row.cableId = cable->id >= 0 ? cable->id : cableId;
			row.outputModuleId = cable->outputModule->id;
			row.outputId = cable->outputId;
			row.inputModuleId = cable->inputModule->id;
			row.inputId = cable->inputId;
			row.outputModule = cable->outputModule;
			row.inputModule = cable->inputModule;
			cables.push_back(row);
			modules[row.outputModuleId] = row.outputModule;
			modules[row.inputModuleId] = row.inputModule;
			indegree.emplace(row.outputModuleId, 0);
			indegree.emplace(row.inputModuleId, 0);
			if (row.outputModuleId != row.inputModuleId) {
				if (next[row.outputModuleId].insert(row.inputModuleId).second)
					indegree[row.inputModuleId]++;
			}
		}

		auto posLess = [&](int64_t a, int64_t b) {
			float ax, ay, bx, by;
			modulePos(modules[a], &ax, &ay);
			modulePos(modules[b], &bx, &by);
			if (ay != by)
				return ay < by;
			if (ax != bx)
				return ax < bx;
			return a < b;
		};

		std::vector<int64_t> ready;
		for (const auto& item : indegree) {
			if (item.second == 0)
				ready.push_back(item.first);
		}
		std::vector<int64_t> order;
		std::set<int64_t> placed;
		while (!ready.empty()) {
			std::sort(ready.begin(), ready.end(), posLess);
			int64_t id = ready.front();
			ready.erase(ready.begin());
			order.push_back(id);
			placed.insert(id);
			std::set<int64_t>& links = next[id];
			for (int64_t to : links) {
				int& degree = indegree[to];
				degree--;
				if (degree == 0)
					ready.push_back(to);
			}
		}
		std::vector<int64_t> rest;
		for (const auto& item : modules) {
			if (!placed.count(item.first))
				rest.push_back(item.first);
		}
		std::sort(rest.begin(), rest.end(), posLess);
		order.insert(order.end(), rest.begin(), rest.end());

		std::map<int64_t, int> rank;
		for (int i = 0; i < (int) order.size(); i++)
			rank[order[i]] = i;

		std::sort(cables.begin(), cables.end(), [&](const FlowCable& a, const FlowCable& b) {
			int aSource = rank[a.outputModuleId];
			int bSource = rank[b.outputModuleId];
			if (aSource != bSource)
				return aSource < bSource;
			if (a.outputId != b.outputId)
				return a.outputId < b.outputId;
			int aDest = rank[a.inputModuleId];
			int bDest = rank[b.inputModuleId];
			if (aDest != bDest)
				return aDest < bDest;
			if (a.inputId != b.inputId)
				return a.inputId < b.inputId;
			return a.cableId < b.cableId;
		});

		std::map<std::string, int> counts;
		for (int64_t id : APP->engine->getModuleIds()) {
			engine::Module* module = APP->engine->getModule(id);
			if (module)
				counts[moduleTitle(module)]++;
		}
		auto label = [&](engine::Module* module) {
			std::string name = moduleTitle(module);
			if (module && counts[name] > 1)
				return name + " " + string::f("%lld", (long long) module->id);
			return name;
		};

		int64_t previousSource = -1;
		for (int i = 0; i < (int) cables.size(); i++) {
			const FlowCable& cable = cables[i];
			CableRow row;
			row.sourceId = cable.outputModuleId;
			row.cableId = cable.cableId;
			row.outputModuleId = cable.outputModuleId;
			row.outputId = cable.outputId;
			row.inputModuleId = cable.inputModuleId;
			row.inputId = cable.inputId;
			row.groupStart = cable.outputModuleId != previousSource;
			row.index = string::f("%d", i + 1);
			row.source = label(cable.outputModule);
			row.sourcePort = portName(cable.outputModule, false, cable.outputId);
			row.dest = label(cable.inputModule);
			row.destPort = portName(cable.inputModule, true, cable.inputId);
			row.voltage = voltageText(cable.outputModule, cable.outputId);
			CableWidget* cableWidget = findCableWidget(row.cableId, row.outputModuleId, row.outputId, row.inputModuleId, row.inputId);
			if (cableWidget && cableWidget->color.a > 0.f) {
				row.color = cableWidget->color;
				row.hasColor = true;
			}
			rows.push_back(row);
			previousSource = cable.outputModuleId;
		}
	}

	void step() override {
		Widget::step();
		refresh();
		float viewW = 200.f;
		float viewH = 120.f;
		if (parent && parent->parent) {
			viewW = parent->parent->box.size.x;
			viewH = parent->parent->box.size.y;
		}
		box.pos = Vec();
		box.size.x = std::max(40.f, viewW);
		float contentH = rows.empty() ? 48.f : (float) rows.size() * ROW_H + 8.f;
		box.size.y = std::max(contentH, viewH);
		// The scroll container has no size of its own. A click hits the container only when its box covers the rows.
		if (parent)
			parent->box.size = box.size;
	}

	void draw(const DrawArgs& args) override {
		int font = uiFontId();
		if (font < 0)
			return;
		nvgSave(args.vg);
		nvgFontFaceId(args.vg, font);
		nvgFontSize(args.vg, 12.f);
		if (rows.empty()) {
			nvgFillColor(args.vg, COL_MUTED);
			nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			float cx = std::min(box.size.x, parent && parent->parent ? parent->parent->box.size.x : box.size.x) * 0.5f;
			nvgText(args.vg, cx, 36.f, "The rack has no cables.", NULL);
			nvgRestore(args.vg);
			return;
		}

		for (int i = 0; i < (int) rows.size(); i++) {
			const CableRow& row = rows[i];
			float y = (float) i * ROW_H;
			NVGcolor textColor = COL_FG;
			NVGcolor mutedColor = COL_MUTED;
			NVGcolor sourceColor = row.groupStart ? COL_FG : COL_DIM;
			NVGcolor lineColor = COL_BORDER;
			if (row.hasColor) {
				NVGcolor fill = row.color;
				fill.a = 1.f;
				nvgBeginPath(args.vg);
				nvgRect(args.vg, 0.f, y, box.size.x, ROW_H);
				nvgFillColor(args.vg, fill);
				nvgFill(args.vg);
				textColor = textForCable(fill);
				mutedColor = textColor;
				sourceColor = textColor;
				lineColor = cableLuma(fill) >= 0.62f ? nvgRGBAf(0.f, 0.f, 0.f, 0.35f) : nvgRGBAf(1.f, 1.f, 1.f, 0.28f);
			}
			else if ((i % 2) == 0) {
				nvgBeginPath(args.vg);
				nvgRect(args.vg, 0.f, y, box.size.x, ROW_H);
				nvgFillColor(args.vg, nvgRGB(0x14, 0x14, 0x17));
				nvgFill(args.vg);
			}
			if (row.groupStart && i > 0) {
				nvgBeginPath(args.vg);
				nvgMoveTo(args.vg, 8.f, y + 0.5f);
				nvgLineTo(args.vg, box.size.x - 8.f, y + 0.5f);
				nvgStrokeColor(args.vg, lineColor);
				nvgStrokeWidth(args.vg, 1.f);
				nvgStroke(args.vg);
			}
			drawCell(args.vg, COL_X[0], y, COL_W[0], ROW_H, row.index, NVG_ALIGN_LEFT, mutedColor);
			drawCell(args.vg, COL_X[1], y, COL_W[1], ROW_H, row.source, NVG_ALIGN_LEFT, sourceColor);
			drawCell(args.vg, COL_X[2], y, COL_W[2], ROW_H, row.sourcePort, NVG_ALIGN_LEFT, textColor);
			drawCell(args.vg, COL_X[3], y, COL_W[3], ROW_H, row.dest, NVG_ALIGN_LEFT, textColor);
			drawCell(args.vg, COL_X[4], y, COL_W[4], ROW_H, row.destPort, NVG_ALIGN_LEFT, textColor);
			drawCell(args.vg, COL_X[5], y, COL_W[5], ROW_H, row.voltage, NVG_ALIGN_RIGHT, mutedColor);
		}
		nvgRestore(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == 0) {
			if (e.pos.y >= 0.f) {
				int index = (int) (e.pos.y / ROW_H);
				if (index >= 0 && index < (int) rows.size()) {
					zoomToCable(rows[index]);
					e.consume(this);
					return;
				}
			}
		}
		Widget::onButton(e);
	}
};


struct CableList : engine::Module {
	CableList() {
		config(0, 0, 0, 0);
	}
};


struct CableListWidget : ModuleWidget {
	explicit CableListWidget(CableList* module) {
		setModule(module);
		box.size = Vec(PANEL_W, RACK_GRID_HEIGHT);

		ui::ScrollWidget* scroll = new ui::ScrollWidget;
		scroll->box.pos = Vec(0.f, TABLE_TOP);
		scroll->box.size = Vec(PANEL_W, RACK_GRID_HEIGHT - TABLE_TOP - 8.f);
		addChild(scroll);

		CableTable* table = new CableTable;
		scroll->container->addChild(table);
	}

	void drawChrome(NVGcontext* vg) {
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(vg, COL_BG);
		nvgFill(vg);

		auto screw = [&](float x, float y) {
			nvgBeginPath(vg);
			nvgCircle(vg, x, y, 4.4f);
			nvgFillColor(vg, nvgRGB(0x46, 0x46, 0x4a));
			nvgFill(vg);
			nvgBeginPath(vg);
			nvgCircle(vg, x, y, 1.5f);
			nvgFillColor(vg, nvgRGB(0x18, 0x18, 0x1b));
			nvgFill(vg);
		};
		screw(7.5f, 7.5f);
		screw(box.size.x - 7.5f, 7.5f);
		screw(7.5f, box.size.y - 7.5f);
		screw(box.size.x - 7.5f, box.size.y - 7.5f);

		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 48.f, box.size.x, TABLE_TOP - 48.f);
		nvgFillColor(vg, COL_RAISED);
		nvgFill(vg);
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, TABLE_TOP, box.size.x, box.size.y - TABLE_TOP);
		nvgFillColor(vg, COL_INSET);
		nvgFill(vg);

		int font = uiFontId();
		if (font < 0)
			return;
		nvgFontFaceId(vg, font);
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		nvgFontSize(vg, 15.f);
		nvgFillColor(vg, COL_FG);
		nvgText(vg, 16.f, 18.f, "Cable List", NULL);
		nvgFontSize(vg, 11.f);
		nvgFillColor(vg, COL_MUTED);
		nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		nvgText(vg, box.size.x - 16.f, 18.f, "Momo Industries", NULL);
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		nvgFontSize(vg, 12.f);
		nvgText(vg, 16.f, 36.f, "Rows follow the signal flow.", NULL);

		nvgFontSize(vg, 11.f);
		nvgFillColor(vg, COL_DIM);
		for (int i = 0; i < 6; i++) {
			int align = (i == 5) ? NVG_ALIGN_RIGHT : NVG_ALIGN_LEFT;
			drawCell(vg, COL_X[i], 48.f, COL_W[i], TABLE_TOP - 48.f, COL_LABEL[i], align, COL_DIM);
		}
	}

	void draw(const DrawArgs& args) override {
		drawChrome(args.vg);
		ModuleWidget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && APP->scene && APP->scene->rack && APP->scene->rack->isSelected(this)) {
			Widget::onButton(e);
			if (e.isConsumed())
				return;
		}
		ModuleWidget::onButton(e);
	}
};


Model* modelCableList = createModel<CableList, CableListWidget>("CableList");
