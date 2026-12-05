#include <algorithm>
#include <functional>
#include <map>
#include <cmath>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rack.hpp>
#include <patch.hpp>
#include <app/AnalysisContext.hpp>
#include <logger.hpp>

#include "Actions.hpp"
#include "LlmClient.hpp"
#include "Snapshot.hpp"
#include "ToolRouter.hpp"
#include "SynthLibrary.hpp"
#include "StudioEngineerTypes.hpp"
#include "ui/EngineerFace.hpp"
#include "ui/Icons.hpp"


using namespace rack;
using namespace studio_engineer;


namespace {

static const float PANEL_W = 36.f * RACK_GRID_WIDTH;
// Browser preview and screenshots have no module, so they keep this height.
static const int PANEL_ROWS = 3;
static const float ROW_DRAG_H = 8.f;

static std::string normalizedHex(const NVGcolor& color) {
	return string::lowercase(color::toHexString(color));
}


static std::string normalizedHex(const std::string& colorHex) {
	return string::lowercase(string::trim(colorHex));
}


static std::string colorLabelAt(size_t index) {
	std::string label = get(settings::cableLabels, index);
	if (!label.empty())
		return label;
	return string::f("Color #%lld", (long long) (index + 1));
}

std::string clipDetail(const std::string& text) {
	std::string detail = redactKey(text);
	if (detail.size() > 12000) {
		detail.resize(12000);
		detail += "\nThe text is truncated.";
	}
	return detail;
}


int findStepByKind(const ChatLine& line, StepKind kind) {
	for (int i = 0; i < (int) line.steps.size(); i++) {
		if (line.steps[i].kind == kind)
			return i;
	}
	return -1;
}


void presentResearch(ChatLine& line, const std::string& research, bool expect) {
	if (research.empty() && !expect)
		return;
	std::string detail = research.empty() ? "The response names no technique." : clipDetail(research);
	std::string full = research.empty() ? detail : redactKey(research);
	int existing = findStepByKind(line, STEP_KIND_RESEARCH);
	if (existing >= 0) {
		ChainStep& step = line.steps[existing];
		step.state = research.empty() ? STEP_FAIL : STEP_OK;
		step.detail = detail;
		step.fullDetail = full;
		step.open = true;
		return;
	}
	ChainStep step;
	step.state = research.empty() ? STEP_FAIL : STEP_OK;
	step.kind = STEP_KIND_RESEARCH;
	step.title = "Research.";
	step.detail = detail;
	step.fullDetail = full;
	step.open = true;
	int plan = findStepByKind(line, STEP_KIND_PLAN);
	if (plan < 0)
		plan = (int) line.steps.size();
	line.steps.insert(line.steps.begin() + plan, step);
}


// Drag API.
// viewportFullRows() counts full rack rows in the rack viewport. A partial row is dropped.
// maxRowSpan() is the drag limit. It is at least 8. It is larger when the viewport shows more full rows.
// RowSpanDrag is the bottom-edge handle. The drag snaps the height through setRowSpan.
// The span is an integer at modules[].data.rowSpan. One-row modules do not use this handle.


bool rackViewportIsLive() {
	if (!APP->scene || !APP->scene->rackScroll)
		return false;
	float height = APP->scene->rackScroll->box.size.y;
	return std::isfinite(height) && height > 1.f && height < 1.0e6f;
}


float rackViewportHeightPx() {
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


int viewportFullRows() {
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


int maxRowSpan() {
	return std::max(8, viewportFullRows());
}


GLFWcursor* rowSpanCursor = NULL;


void setRowSpanCursor(bool resize) {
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


void scrollRackAtVerticalEdge() {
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


const char* stepStateTag(StepState state) {
	switch (state) {
		case STEP_OK: return "ok";
		case STEP_FAIL: return "fail";
		case STEP_RUN: return "running";
		default: return "wait";
	}
}


std::string indentLines(const std::string& text, const std::string& prefix) {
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


struct StudioEngineerWidget : ModuleWidget {
	EngineerFace* face = NULL;
	WeakPtr<EngineerPanel> panel;
	std::shared_ptr<Job> job;
	PermuteRunState permuteRun;
	std::vector<ChatLine> lines;
	std::string promptText;
	std::string contextLine = "Context: the whole patch.";
	std::string previousChange;
	bool contextCacheValid = false;
	std::vector<int64_t> cachedContextIds;
	std::vector<int64_t> cachedRackModuleIds;
	int contentRevision = 0;
	int layoutRevision = 0;
	int variation = 1;
	bool permuteMode = true;
	bool busy = false;
	bool apiOk = false;
	bool expectResearch = false;
	bool askHasUserRequest = false;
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
		view->layoutRevision = &layoutRevision;
		view->promptText = &promptText;
		view->permuteMode = &permuteMode;
		view->busy = &busy;
		view->apiOk = &apiOk;
		view->copiedUntil = &copiedUntil;
		view->contextLine = &contextLine;
		view->onSend = [this, view]() {
			if (view->prompt)
				promptText = view->prompt->requestText();
			send(view->prompt);
		};
		view->onStop = [this]() {
			stopRequest();
		};
		if (view->prompt) {
			view->prompt->onChipRemoved = [this](int64_t moduleId) {
				removeChipEverywhere(moduleId);
			};
		}
		view->onMode = [this](bool permute) {
			permuteMode = permute;
		};
		view->onCopy = [this]() {
			copyTranscript();
		};
		view->onExport = [this]() {
			exportTranscriptMarkdown();
		};
		view->onExpand = [this]() {
			togglePanel();
		};
		view->onToggle = [this](int line, int step) {
			toggleStep(line, step);
		};
		if (view->transcript)
			view->transcript->onCopyLine = [this](int line) {
				copyTurn(line);
			};
	}

	std::string formatTranscriptForClipboard() const {
		if (lines.empty())
			return "";
		std::string out = "# Sloppy Studio Engineer Transcript\n\n";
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

	std::string formatTurnForClipboard(int index) const {
		if (index < 0 || index >= (int) lines.size())
			return "";
		const ChatLine& line = lines[index];
		if (line.user) {
			std::string out = "User Prompt";
			if (!line.mode.empty())
				out += " (" + line.mode + ")";
			out += "\n";
			if (!line.context.empty())
				out += line.context + "\n";
			out += line.text + "\n";
			return redactKey(out);
		}
		std::string out = line.summary.empty() ? "The request is in progress.\n" : (line.summary + "\n");
		for (const ChainStep& step : line.steps) {
			out += "- " + step.title + "\n";
			const std::string& body = !step.fullDetail.empty() ? step.fullDetail : step.detail;
			if (!body.empty())
				out += indentLines(string::trim(body), "  ");
		}
		if (!line.finalOutput.empty())
			out += "\nFinal Output\n" + string::trim(line.finalOutput) + "\n";
		return redactKey(out);
	}

	void copyTurn(int index) {
		if (!APP->window || !APP->window->win)
			return;
		std::string text = formatTurnForClipboard(index);
		if (text.empty())
			return;
		glfwSetClipboardString(APP->window->win, text.c_str());
		copiedUntil = system::getTime() + 1.5;
	}

	void exportTranscriptMarkdown() {
		if (lines.empty())
			return;
		std::string path = APP->patch ? APP->patch->path : "";
		if (path.empty())
			return;
		std::string outPath = system::getDirectory(path) + "/" + system::getStem(path) + ".studio-engineer.md";
		std::string text = formatTranscriptForClipboard();
		text += "\n## Mermaid\n\n```mermaid\n";
		text += signalMermaid(getAnalysisContext(), std::vector<int64_t>());
		text += "\n```\n";
		std::vector<uint8_t> bytes(text.begin(), text.end());
		system::writeFile(outPath, bytes);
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

	void forEachPrompt(std::function<void(PromptField*)> fn) {
		if (face && face->prompt)
			fn(face->prompt);
		EngineerPanel* live = panel;
		if (live && live->face && live->face->prompt && live->face->prompt != (face ? face->prompt : NULL))
			fn(live->face->prompt);
	}

	void removeChipEverywhere(int64_t moduleId) {
		forEachPrompt([&](PromptField* prompt) {
			prompt->removeChipByModuleId(moduleId, false);
		});
		app::removeModuleFromAnalysisContext(moduleId);
		contextCacheValid = false;
	}

	static std::string labelForModuleId(int64_t id) {
		if (!APP->engine)
			return string::f("module %lld", (long long) id);
		engine::Module* module = APP->engine->getModule(id);
		if (!module || !module->model)
			return string::f("module %lld", (long long) id);
		std::string name = module->model->name.empty() ? module->model->slug : module->model->name;
		return name + " " + string::f("%lld", (long long) id);
	}

	void syncChatChips() {
		// Browser previews also step ModuleWidgets. Only the live rack module owns chips.
		if (!onRack())
			return;

		// Only insert newly queued chips. Do not rebuild from analysis context.
		// Send clears the input chips while context stays set.
		std::vector<app::ChatModuleRef> pending = app::takePendingChatModules();
		if (pending.empty()) {
			// Drop prompt chips for modules that no longer exist on the rack.
			forEachPrompt([&](PromptField* prompt) {
				for (int i = (int) prompt->chips.size() - 1; i >= 0; i--) {
					int64_t id = prompt->chips[i].moduleId;
					if (APP->engine && APP->engine->getModule(id))
						continue;
					prompt->removeChipAt(i, false);
				}
			});
			return;
		}

		bool inserted = false;
		forEachPrompt([&](PromptField* prompt) {
			for (const app::ChatModuleRef& ref : pending) {
				if (prompt->hasChip(ref.id))
					continue;
				bool focused = APP->event && prompt == APP->event->selectedWidget;
				if (!focused)
					prompt->cursor = prompt->selection = (int) prompt->text.size();
				std::string label = ref.label.empty() ? labelForModuleId(ref.id) : ref.label;
				prompt->insertChip(ref.id, label);
				inserted = true;
			}
		});
		if (inserted) {
			PromptField* focus = NULL;
			EngineerPanel* live = panel;
			if (live && live->face && live->face->prompt)
				focus = live->face->prompt;
			else if (face && face->prompt)
				focus = face->prompt;
			if (focus && APP->event)
				APP->event->setSelectedWidget(focus);
			contextCacheValid = false;
		}
	}

	void resetChatContext() {
		// Clears chat transcript, prompt chips, and analysis context.
		// Keeps Core/Notes role text and the LLM system prompts.
		app::clearAnalysisContext();
		app::clearHoveredAnalysisModule();
		clearPrompts();
		lines.clear();
		contentRevision++;
		layoutRevision++;
		previousChange.clear();
		contextCacheValid = false;
		contextLine = "Context: the whole patch.";
	}

	void openPanel() {
		if (panel || !APP->scene)
			return;
		EngineerPanel* live = new EngineerPanel;
		bindFace(live->face);
		if (live->face && live->face->prompt) {
			if (face && face->prompt)
				live->face->prompt->copyFrom(*face->prompt);
			else
				live->face->prompt->setExternalText(promptText, true);
		}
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
		layoutRevision++;
	}

	void appendContextMenu(Menu* menu) override {
		ModuleWidget::appendContextMenu(menu);
		menu->addChild(new MenuSeparator);
		menu->addChild(createSubmenuItem("Cable guardrails", "", [=](Menu* submenu) {
			submenu->addChild(createSubmenuItem<ui::ColorDotMenuItem>("Locked cable color", "", [=](Menu* colorMenu) {
				colorMenu->addChild(createCheckMenuItem("None", "",
					[]() {
						return normalizedHex(settings::lockedCableColor).empty() || normalizedHex(settings::lockedCableColor) == "none";
					},
					[]() {
						settings::lockedCableColor.clear();
						settings::saveUser();
					}));
				for (size_t i = 0; i < settings::cableColors.size(); i++) {
					NVGcolor color = settings::cableColors[i];
					std::string colorHex = normalizedHex(color);
					ui::ColorDotMenuItem* item = createCheckMenuItem<ui::ColorDotMenuItem>(colorLabelAt(i), "",
						[=]() {
							return normalizedHex(settings::lockedCableColor) == colorHex;
						},
						[=]() {
							settings::lockedCableColor = color::toHexString(color);
							settings::saveUser();
						});
					item->color = color;
					colorMenu->addChild(item);
				}
			}));
			submenu->addChild(createSubmenuItem<ui::ColorDotMenuItem>("Agent cable color", "", [=](Menu* colorMenu) {
				for (size_t i = 0; i < settings::cableColors.size(); i++) {
					NVGcolor color = settings::cableColors[i];
					std::string colorHex = normalizedHex(color);
					ui::ColorDotMenuItem* item = createCheckMenuItem<ui::ColorDotMenuItem>(colorLabelAt(i), "",
						[=]() {
							return normalizedHex(settings::agentCableColor) == colorHex;
						},
						[=]() {
							settings::agentCableColor = color::toHexString(color);
							settings::saveUser();
						});
					item->color = color;
					colorMenu->addChild(item);
				}
			}));
		}));
		menu->addChild(createMenuItem("Reset chat context", "", [this]() {
			resetChatContext();
		}));
	}

	bool onRack() {
		StudioEngineer* engineer = dynamic_cast<StudioEngineer*>(module);
		if (!engineer || !APP->scene || !APP->scene->rack)
			return false;
		return APP->scene->rack->getModule(engineer->id) == this;
	}

	void updateContextLine() {
		std::vector<int64_t> ids = getAnalysisContext();
		if (ids.empty() || !APP->engine) {
			if (!contextCacheValid || !cachedContextIds.empty()) {
				cachedContextIds.clear();
				cachedRackModuleIds.clear();
				contextLine = "Context: the whole patch.";
				contextCacheValid = true;
			}
			return;
		}
		std::vector<int64_t> allIds = APP->engine->getModuleIds();
		if (contextCacheValid && ids == cachedContextIds && allIds == cachedRackModuleIds)
			return;
		cachedContextIds = ids;
		cachedRackModuleIds = allIds;
		contextLine = contextSentence(ids);
		contextCacheValid = true;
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
		line.mode = permute ? "Permute" : "Ask";
		line.context = contextSentence(ids);
		line.summary = "The request is in progress.";
		line.summaryState = STEP_RUN;

		ChainStep readStep;
		readStep.state = STEP_OK;
		readStep.kind = STEP_KIND_CONTEXT;
		readStep.title = "Rack read the context.";
		readStep.detail = line.context;
		readStep.open = true;
		line.steps.push_back(readStep);

		ChainStep sendStep;
		sendStep.state = STEP_RUN;
		sendStep.kind = STEP_KIND_SEND;
		sendStep.roundNumber = 1;
		sendStep.title = "Rack sends the request.";
		line.steps.push_back(sendStep);

		if (expectResearch) {
			ChainStep study;
			study.state = STEP_WAIT;
			study.kind = STEP_KIND_RESEARCH;
			study.title = "Research.";
			line.steps.push_back(study);
		}

		ChainStep planStep;
		planStep.state = STEP_WAIT;
		planStep.kind = STEP_KIND_PLAN;
		planStep.roundNumber = 1;
		planStep.title = permute ? "Rack receives the plan." : "Rack receives the answer.";
		line.steps.push_back(planStep);

		pushLine(line);
	}

	void markActiveSendDone(ChatLine& line) {
		for (int i = (int) line.steps.size() - 1; i >= 0; i--) {
			ChainStep& step = line.steps[i];
			if (step.state == STEP_RUN && step.kind == STEP_KIND_SEND) {
				step.state = STEP_OK;
				if (step.roundNumber > 1)
					step.title = string::f("Round %d: Rack sent the request.", step.roundNumber);
				else
					step.title = "Rack sent the request.";
				return;
			}
		}
	}

	void cancelChain() {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markActiveSendDone(line);
		for (int i = (int) line.steps.size() - 1; i >= 0; i--) {
			if (line.steps[i].state == STEP_WAIT || line.steps[i].state == STEP_RUN) {
				if (line.steps[i].kind == STEP_KIND_SEND && line.steps[i].state == STEP_OK)
					continue;
				if (line.steps[i].kind == STEP_KIND_SEND)
					continue;
				if (line.steps[i].detail.empty() && line.steps[i].fullDetail.empty())
					line.steps.erase(line.steps.begin() + i);
				else if (line.steps[i].state == STEP_RUN || line.steps[i].state == STEP_WAIT)
					line.steps[i].state = STEP_FAIL;
			}
		}
		permuteRun.stopReason = PERMUTE_STOP_CANCELLED;
		std::string stopSummary = formatPermuteStopSummary(
			permuteRun.stopReason, permuteRun.roundsCompleted, permuteRun.totalApplied, permuteRun.totalFailures);
		INFO("Permute end: reason=%s rounds=%d applied=%d fail=%d",
			permuteStopReasonTag(permuteRun.stopReason),
			permuteRun.roundsCompleted, permuteRun.totalApplied, permuteRun.totalFailures);
		ChainStep stopStep;
		stopStep.state = STEP_FAIL;
		stopStep.kind = STEP_KIND_ERROR;
		stopStep.title = stopSummary;
		stopStep.detail = "The user stopped the request.";
		stopStep.fullDetail = stopStep.detail;
		stopStep.open = true;
		line.steps.push_back(stopStep);
		if (permuteRun.totalApplied > 0) {
			ChainStep undoStep;
			undoStep.state = STEP_OK;
			undoStep.kind = STEP_KIND_UNDO;
			undoStep.title = "Undo restores the previous patch.";
			line.steps.push_back(undoStep);
		}
		line.summary = stopSummary;
		line.summaryState = STEP_FAIL;
		line.open = true;
		contentRevision++;
	}

	void stopRequest() {
		if (!busy && !(job && job->busy))
			return;
		if (job) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->cancelled = true;
			job->continueNextRound = false;
			job->roundExecuted = true;
			job->busy = false;
			job->events.clear();
			job->cv.notify_all();
		}
		busy = false;
		if (permuteRun.complex)
			commitPermuteHistory();
		cancelChain();
	}

	void failChain(const std::string& detail, bool sent) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		int sendIdx = findStepByKind(line, STEP_KIND_SEND);
		if (!sent && sendIdx >= 0) {
			line.steps[sendIdx].state = STEP_FAIL;
			line.steps[sendIdx].title = "The request failed.";
			line.steps[sendIdx].detail = detail;
			line.steps[sendIdx].fullDetail = detail;
			line.steps[sendIdx].open = true;
			if ((int) line.steps.size() > sendIdx + 1)
				line.steps.resize((size_t) sendIdx + 1);
		}
		else {
			markActiveSendDone(line);
			for (int i = (int) line.steps.size() - 1; i >= 0; i--) {
				if (line.steps[i].state == STEP_WAIT && line.steps[i].detail.empty())
					line.steps.erase(line.steps.begin() + i);
			}
			ChainStep failStep;
			failStep.state = STEP_FAIL;
			failStep.kind = STEP_KIND_ERROR;
			failStep.title = "The request failed.";
			failStep.detail = clipDetail(detail);
			failStep.fullDetail = detail;
			failStep.open = true;
			line.steps.push_back(failStep);
		}
		if (permuteRun.stopReason == PERMUTE_STOP_NONE)
			permuteRun.stopReason = PERMUTE_STOP_API_FAILED;
		std::string stopSummary = formatPermuteStopSummary(
			permuteRun.stopReason, permuteRun.roundsCompleted, permuteRun.totalApplied, permuteRun.totalFailures);
		INFO("Permute end: reason=%s rounds=%d applied=%d fail=%d",
			permuteStopReasonTag(permuteRun.stopReason),
			permuteRun.roundsCompleted, permuteRun.totalApplied, permuteRun.totalFailures);
		if (permuteRun.totalApplied > 0) {
			ChainStep undoStep;
			undoStep.state = STEP_OK;
			undoStep.kind = STEP_KIND_UNDO;
			undoStep.title = "Undo restores the previous patch.";
			line.steps.push_back(undoStep);
		}
		line.summary = stopSummary;
		line.summaryState = STEP_FAIL;
		line.open = true;
		contentRevision++;
	}

	void finishAsk(const std::string& text, const std::vector<int64_t>& ids, bool hasUserRequest) {
		int index = lastChainIndex();
		if (index < 0)
			return;
		ChatLine& line = lines[index];
		markActiveSendDone(line);
		int planIdx = findStepByKind(line, STEP_KIND_PLAN);
		if (planIdx >= 0) {
			line.steps[planIdx].state = STEP_OK;
			line.steps[planIdx].title = hasUserRequest ? "Rack received the answer." : "Rack received the analysis.";
			line.steps[planIdx].detail = clipDetail(text);
			line.steps[planIdx].fullDetail = redactKey(text);
			line.steps[planIdx].open = true;
		}
		if (!hasUserRequest) {
			std::vector<std::string> names = inspectedNames(ids);
			if (names.empty()) {
				ChainStep step;
				step.state = STEP_OK;
				step.kind = STEP_KIND_ACTION;
				step.title = "The rack has no modules.";
				line.steps.push_back(step);
			}
			else {
				int shown = std::min(12, (int) names.size());
				for (int i = 0; i < shown; i++) {
					ChainStep step;
					step.state = STEP_OK;
					step.kind = STEP_KIND_ACTION;
					step.title = "Rack inspected " + names[i] + ".";
					line.steps.push_back(step);
				}
				if ((int) names.size() > shown) {
					ChainStep step;
					step.state = STEP_OK;
					step.kind = STEP_KIND_ACTION;
					step.title = string::f("Rack inspected %d more modules.", (int) names.size() - shown);
					line.steps.push_back(step);
				}
			}
		}
		line.finalOutput = redactKey(text);
		line.summary = hasUserRequest ? "Rack answered the request." : "Rack completed the analysis.";
		line.summaryState = STEP_OK;
		line.open = true;
		contentRevision++;
	}

	std::vector<ChatMessage> buildAskMessages(const std::string& systemPrompt, const std::string& userPrompt) const {
		std::vector<ChatMessage> messages;
		messages.push_back({"system", systemPrompt});

		struct TurnPair {
			std::string user;
			std::string assistant;
		};
		std::vector<TurnPair> turns;
		for (size_t i = 0; i + 1 < lines.size(); i++) {
			const ChatLine& u = lines[i];
			const ChatLine& a = lines[i + 1];
			if (!u.user || !a.chain || a.summaryState != STEP_OK)
				continue;
			std::string uText = string::trim(u.text);
			std::string aText = string::trim(a.finalOutput);
			if (uText.empty() || aText.empty())
				continue;
			if (aText.size() > 3000) {
				aText.resize(3000);
				aText += "\n...";
			}
			turns.push_back({uText, aText});
		}

		const size_t maxTurns = 6;
		const size_t maxHistoryChars = 16000;
		size_t startIdx = turns.size() > maxTurns ? (turns.size() - maxTurns) : 0;
		size_t totalChars = 0;
		size_t firstIncluded = turns.size();
		for (size_t i = turns.size(); i > startIdx; i--) {
			const TurnPair& pair = turns[i - 1];
			size_t pairChars = pair.user.size() + pair.assistant.size();
			if (totalChars + pairChars > maxHistoryChars && firstIncluded < turns.size())
				break;
			totalChars += pairChars;
			firstIncluded = i - 1;
		}
		for (size_t i = firstIncluded; i < turns.size(); i++) {
			messages.push_back({"user", turns[i].user});
			messages.push_back({"assistant", turns[i].assistant});
		}

		messages.push_back({"user", userPrompt});
		return messages;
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
			int plan = findStepByKind(line, STEP_KIND_PLAN);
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
			planStep.kind = STEP_KIND_PLAN;
			planStep.roundNumber = round.roundNumber;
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
			nextStep.kind = STEP_KIND_NEXT_ROUND;
			nextStep.roundNumber = round.roundNumber + 1;
			switch (round.continueReason) {
				case CONTINUE_ERROR:
					nextStep.title = string::f("Round %d: Rack retries after an error.", round.roundNumber + 1);
					break;
				case CONTINUE_UNWIRED:
					nextStep.title = string::f("Round %d: Rack continues to connect new modules.", round.roundNumber + 1);
					break;
				case CONTINUE_PLAN:
				case CONTINUE_EMPTY:
				case CONTINUE_NONE:
				default:
					nextStep.title = string::f("Round %d: Rack continues the plan.", round.roundNumber + 1);
					break;
			}
			nextStep.detail = string::f("Rack sent round %d results back to the model.", round.roundNumber);
			nextStep.fullDetail = redactKey(round.feedbackForModel);
			nextStep.open = false;
			line.steps.push_back(nextStep);

			ChainStep sendNext;
			sendNext.state = STEP_RUN;
			sendNext.kind = STEP_KIND_SEND;
			sendNext.roundNumber = round.roundNumber + 1;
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

		if (permuteRun.stopReason == PERMUTE_STOP_NONE) {
			if (permuteRun.lastWantedContinue) {
				if (permuteRun.roundsCompleted >= MAX_PERMUTE_ROUNDS)
					permuteRun.stopReason = PERMUTE_STOP_ROUND_LIMIT;
				else if (permuteRun.totalApplied >= MAX_TOTAL_ACTIONS)
					permuteRun.stopReason = PERMUTE_STOP_ACTION_BUDGET;
				else
					permuteRun.stopReason = PERMUTE_STOP_MODEL_DONE;
			}
			else {
				permuteRun.stopReason = PERMUTE_STOP_MODEL_DONE;
			}
		}

		std::string stopSummary = formatPermuteStopSummary(
			permuteRun.stopReason, permuteRun.roundsCompleted, permuteRun.totalApplied, permuteRun.totalFailures);
		INFO("Permute end: reason=%s rounds=%d applied=%d fail=%d model_done=%s wanted_continue=%s",
			permuteStopReasonTag(permuteRun.stopReason),
			permuteRun.roundsCompleted, permuteRun.totalApplied, permuteRun.totalFailures,
			permuteRun.lastModelDone ? "true" : "false",
			permuteRun.lastWantedContinue ? continueReasonTag(permuteRun.lastContinueReason) : "no");

		ChainStep stopStep;
		bool limited = permuteRun.stopReason == PERMUTE_STOP_ROUND_LIMIT
			|| permuteRun.stopReason == PERMUTE_STOP_ACTION_BUDGET;
		stopStep.state = limited ? STEP_FAIL : STEP_OK;
		stopStep.kind = limited ? STEP_KIND_ERROR : STEP_KIND_GENERIC;
		stopStep.title = stopSummary;
		stopStep.detail = string::f(
			"done=%s\nwanted_continue=%s\nrounds=%d/%d\nactions=%d/%d\nfailures=%d",
			permuteRun.lastModelDone ? "true" : "false",
			permuteRun.lastWantedContinue ? continueReasonTag(permuteRun.lastContinueReason) : "no",
			permuteRun.roundsCompleted, MAX_PERMUTE_ROUNDS,
			permuteRun.totalApplied, MAX_TOTAL_ACTIONS,
			permuteRun.totalFailures);
		stopStep.fullDetail = stopStep.detail;
		stopStep.open = true;
		line.steps.push_back(stopStep);

		if (permuteRun.totalApplied > 0) {
			ChainStep undoStep;
			undoStep.state = STEP_OK;
			undoStep.kind = STEP_KIND_UNDO;
			undoStep.title = "Undo restores the previous patch.";
			line.steps.push_back(undoStep);
			line.summary = stopSummary;
			line.summaryState = limited ? STEP_FAIL : STEP_OK;
			line.finalOutput = string::trim(permuteRun.combinedSummary) + "\n\n" + stopSummary + "\n\n"
				+ signalMermaid(permuteRun.contextIds, permuteRun.addedIds);
		}
		else {
			line.summary = stopSummary;
			line.summaryState = (permuteRun.totalFailures > 0 || limited) ? STEP_FAIL : STEP_OK;
			line.finalOutput = stopSummary + "\n\n" + signalMermaid(permuteRun.contextIds, permuteRun.addedIds);
		}
		line.open = true;
		contentRevision++;
	}

	void send(PromptField* sourcePrompt = NULL) {
		if (busy || !onRack())
			return;
		if (sourcePrompt)
			promptText = sourcePrompt->requestText();
		std::string request = string::trim(promptText);
		std::string shown = sourcePrompt ? sourcePrompt->displayText() : request;
		if (shown.empty())
			shown = request;
		bool permute = permuteMode;
		ApiConfig api = resolveApiConfig();

		int thisVariation = 0;
		std::string userLine;
		if (permute) {
			thisVariation = variation;
			if (request.empty() && shown.empty())
				userLine = string::f("Permute the patch. Variation %d.", thisVariation);
			else
				userLine = shown.empty() ? request : shown;
		}
		else {
			userLine = (request.empty() && shown.empty()) ? "Analyze the patch." : (shown.empty() ? request : shown);
		}

		std::vector<int64_t> contextIds = getAnalysisContext();
		std::string ctxSentence = contextSentence(contextIds);
		expectResearch = permute && promptNeedsResearch(request);
		askHasUserRequest = !permute && !request.empty();

		ChatLine user;
		user.user = true;
		user.mode = permute ? "Permute" : "Ask";
		user.context = ctxSentence;
		user.text = userLine;
		pushLine(user);
		beginChain(contextIds, permute);

		if (!api.valid) {
			failChain("The API key is empty. The Help menu has the key field.", false);
			return;
		}
		if (permute)
			variation++;
		clearPrompts();

		std::string snapshot = describeSnapshot(contextIds);
		std::string userPrompt = snapshot;
		std::string libraryBlock;
		bool wantsLibrary = expectResearch || promptNeedsResearch(request);
		if (wantsLibrary && !request.empty()) {
			ToolResult lib = ToolRouter::shared().searchLibrary(request, 5);
			libraryBlock = lib.text;
			int chainIdx = lastChainIndex();
			if (chainIdx >= 0) {
				presentResearch(lines[chainIdx], libraryBlock, true);
				contentRevision++;
			}
			if (!lib.libraryHits.empty())
				userPrompt = "Local library excerpts:\n" + libraryBlock + "\n\n" + userPrompt;
		}
		if (permute) {
			if (!request.empty())
				userPrompt = "User request: " + request + "\n\n" + userPrompt;
			else
				userPrompt = "User request: none.\n\n" + userPrompt;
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
		else {
			userPrompt = "User question: " + (request.empty() ? std::string("Analyze the patch.") : request) + "\n\n" + userPrompt;
		}

		std::string systemPrompt = permute
			? permuteSystemPrompt(promptWantsModules(request), expectResearch, !request.empty())
			: askSystemPrompt(!request.empty());

		permuteRun.reset();
		if (permute) {
			permuteRun.complex = new history::ComplexAction;
			permuteRun.complex->name = "permute patch";
			permuteRun.contextIds = contextIds;
			permuteRun.expectResearch = expectResearch;
			permuteRun.selfModuleId = module ? module->id : -1;
		}

		if (job) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->cancelled = true;
			job->cv.notify_all();
		}
		job = std::make_shared<Job>();
		job->busy = true;
		busy = true;
		std::shared_ptr<Job> jobRef = job;
		std::string url = api.url;
		std::string key = api.key;
		std::string modelName = api.model;
		if (permute) {
			std::thread([jobRef, url, key, modelName, systemPrompt, userPrompt]() {
				runPermuteWorker(jobRef, url, key, modelName, systemPrompt, userPrompt);
			}).detach();
		}
		else {
			std::vector<ChatMessage> askMessages = buildAskMessages(systemPrompt, userPrompt);
			std::thread([jobRef, url, key, modelName, askMessages]() {
				runAskWorker(jobRef, url, key, modelName, askMessages);
			}).detach();
		}
	}

	void pollJob() {
		if (!job)
			return;

		std::deque<JobEvent> pending;
		{
			std::lock_guard<std::mutex> lock(job->mutex);
			busy = job->busy;
			pending.swap(job->events);
		}

		bool wasCancelled = false;
		{
			std::lock_guard<std::mutex> lock(job->mutex);
			wasCancelled = job->cancelled;
		}
		if (wasCancelled) {
			busy = false;
			return;
		}

		for (const JobEvent& ev : pending) {
			switch (ev.type) {
				case JobEventType::RoundReady: {
					bool continueNext = false;
					std::string nextFeedback;
					if (!onRack()) {
						permuteRun.stopReason = PERMUTE_STOP_NOT_ON_RACK;
						commitPermuteHistory();
						failChain("The module is not on the rack.", true);
					}
					else {
						RoundResult round = executePermuteRound(redactKey(ev.text), ev.roundNumber, permuteRun);
						permuteRun.lastModelDone = round.modelDone;
						permuteRun.lastWantedContinue = round.wantedContinue;
						permuteRun.lastContinueReason = round.continueReason;
						if (round.stopReason != PERMUTE_STOP_NONE)
							permuteRun.stopReason = round.stopReason;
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
					break;
				}
				case JobEventType::Failed: {
					if (ev.permute) {
						permuteRun.stopReason = PERMUTE_STOP_API_FAILED;
						commitPermuteHistory();
					}
					std::string err = redactKey(ev.text);
					failChain(err.empty() ? "The request failed." : err, true);
					break;
				}
				case JobEventType::Done: {
					if (ev.permute)
						finishPermuteRun();
					else
						finishAsk(redactKey(ev.text), getAnalysisContext(), askHasUserRequest);
					break;
				}
			}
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
		if (onRack()) {
			if (app::takeChatResetRequest())
				resetChatContext();
			syncChatChips();
		}
		updateContextLine();
		apiOk = resolveApiConfig().valid;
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

} // namespace


Model* modelStudioEngineer = createModel<StudioEngineer, StudioEngineerWidget>("SloppyStudioEngineer");
