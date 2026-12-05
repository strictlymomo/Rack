#include "EngineerFace.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Icons.hpp"


using namespace rack;

namespace studio_engineer {

void SendButton::draw(const DrawArgs& args) {
	nvgSave(args.vg);
	if (!prepareNotes(args.vg)) {
		nvgRestore(args.vg);
		return;
	}
	nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	NVGcolor color = TEXT_MUTED;
	if (enabled)
		color = stopping ? TEXT_FAIL : TEXT_TITLE;
	nvgFillColor(args.vg, color);
	nvgText(args.vg, box.size.x * 0.5f, box.size.y * 0.5f, stopping ? "Stop" : "Send", NULL);
	nvgRestore(args.vg);
}


void SendButton::onButton(const ButtonEvent& e) {
	if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
		e.consume(this);
		if (e.action == GLFW_PRESS && enabled && action)
			action();
		return;
	}
	OpaqueWidget::onButton(e);
}


EngineerFace::EngineerFace() {
	conversation = new Conversation;
	transcript = conversation->transcript;
	addChild(conversation);

	prompt = new PromptField;
	prompt->placeholder = "Type a request.";
	prompt->onSubmit = [this]() {
		if (!live)
			return;
		if (busy && *busy) {
			if (onStop)
				onStop();
			return;
		}
		if (onSend)
			onSend();
	};
	prompt->onEdit = [this](const std::string& value) {
		if (live && promptText)
			*promptText = value;
	};
	addChild(prompt);

	sendButton = new SendButton;
	sendButton->action = [this]() {
		if (!live)
			return;
		if (busy && *busy) {
			if (onStop)
				onStop();
			return;
		}
		if (onSend)
			onSend();
	};
	addChild(sendButton);
}


void EngineerFace::detach() {
	live = false;
	lines = NULL;
	revision = NULL;
	layoutRevision = NULL;
	promptText = NULL;
	permuteMode = NULL;
	busy = NULL;
	apiOk = NULL;
	copiedUntil = NULL;
	contextLine = NULL;
}


void EngineerFace::layoutHeader(NVGcontext* vg) {
	float w = box.size.x;
	std::string ctx = contextLine ? *contextLine : "";
	if (headerLayoutValid && std::fabs(w - cachedHeaderWidth) <= 0.5f && ctx == cachedHeaderContext)
		return;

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
	exportBox = math::Rect(math::Vec(expandBox.pos.x - 2.f - iconW, 0.f), math::Vec(iconW, iconH));
	copyBox = math::Rect(math::Vec(exportBox.pos.x - 2.f - iconW, 0.f), math::Vec(iconW, iconH));
	float right = copyBox.pos.x - 10.f;
	float askW = widthOf("Ask");
	askBox = math::Rect(math::Vec(right - askW, 0.f), math::Vec(askW + 2.f, HEADER_H));
	right = askBox.pos.x - 12.f;
	float permuteW = widthOf("Permute");
	permuteBox = math::Rect(math::Vec(right - permuteW, 0.f), math::Vec(permuteW + 2.f, HEADER_H));
	cachedTitleW = widthOf("Sloppy Studio Engineer");
	showContext = false;
	if (!ctx.empty()) {
		float contextW = fontOk ? notesTextWidth(vg, ctx.c_str()) : 7.2f * (float) ctx.size();
		if (8.f + cachedTitleW + 12.f + contextW < permuteBox.pos.x - 8.f)
			showContext = true;
	}
	if (vg)
		nvgRestore(vg);

	cachedHeaderWidth = w;
	cachedHeaderContext = ctx;
	headerLayoutValid = fontOk;
}


void EngineerFace::step() {
	if (!live)
		return;
	// Keep plain text in sync across faces. Never call setExternalText when chips exist.
	if (prompt && promptText && APP->event && prompt != APP->event->selectedWidget
		&& prompt->chips.empty() && prompt->requestText() != *promptText)
		prompt->setExternalText(*promptText, false);
	if (sendButton) {
		sendButton->stopping = busy && *busy;
		sendButton->enabled = true;
	}
	if (transcript) {
		transcript->lines = lines;
		transcript->revision = revision;
		transcript->layoutRevision = layoutRevision;
		transcript->onToggle = onToggle;
	}
	float w = std::max(40.f, box.size.x);
	float promptW = std::max(20.f, w - 56.f);
	promptAreaH = prompt ? std::max(PROMPT_H, prompt->preferredHeight(promptW)) : PROMPT_H;
	float h = std::max(HEADER_H + promptAreaH + 20.f, box.size.y);
	if (conversation) {
		conversation->box.pos = Vec(0.f, HEADER_H);
		conversation->box.size = Vec(w, std::max(20.f, h - HEADER_H - promptAreaH));
	}
	if (sendButton) {
		sendButton->box.pos = Vec(w - 56.f, h - promptAreaH);
		sendButton->box.size = Vec(56.f, promptAreaH);
	}
	if (prompt) {
		prompt->box.pos = Vec(0.f, h - promptAreaH);
		prompt->box.size = Vec(promptW, promptAreaH);
	}
	layoutHeader(APP->window ? APP->window->vg : NULL);
	Widget::step();
}


void EngineerFace::drawHeader(NVGcontext* vg) {
	layoutHeader(vg);
	if (!prepareNotes(vg))
		return;
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	float cy = HEADER_H * 0.5f;
	nvgFillColor(vg, TEXT_TITLE);
	nvgText(vg, 8.f, cy, "Sloppy Studio Engineer", NULL);
	if (showContext && contextLine) {
		nvgFillColor(vg, TEXT_DETAIL);
		nvgText(vg, 8.f + cachedTitleW + 12.f, cy, contextLine->c_str(), NULL);
	}
	auto modeText = [&](const char* label, math::Rect modeBox, bool active) {
		nvgFillColor(vg, active ? TEXT_TITLE : TEXT_MUTED);
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		nvgText(vg, modeBox.pos.x, cy, label, NULL);
		if (active) {
			nvgBeginPath(vg);
			nvgMoveTo(vg, modeBox.pos.x, HEADER_H - 3.f);
			nvgLineTo(vg, modeBox.pos.x + modeBox.size.x - 2.f, HEADER_H - 3.f);
			nvgStrokeColor(vg, TEXT_TITLE);
			nvgStrokeWidth(vg, 1.f);
			nvgStroke(vg);
		}
	};
	bool permute = permuteMode && *permuteMode;
	modeText("Permute", permuteBox, permute);
	modeText("Ask", askBox, !permute);
	bool copied = copiedUntil && (*copiedUntil > system::getTime());
	bool hasLines = lines && !lines->empty();
	NVGcolor copyColor = copied ? TEXT_TITLE : (hasLines ? TEXT_DETAIL : TEXT_MUTED);
	drawCopyIcon(vg, copyBox, copyColor, copied);
	nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	nvgFillColor(vg, hasLines ? TEXT_DETAIL : TEXT_MUTED);
	nvgText(vg, exportBox.pos.x + exportBox.size.x * 0.5f, cy, "MD", NULL);
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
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
	nvgMoveTo(vg, 0.f, box.size.y - promptAreaH + 0.5f);
	nvgLineTo(vg, box.size.x, box.size.y - promptAreaH + 0.5f);
	nvgStrokeColor(vg, rule);
	nvgStrokeWidth(vg, 1.f);
	nvgStroke(vg);
}


void EngineerFace::draw(const DrawArgs& args) {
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


void EngineerFace::onButton(const ButtonEvent& e) {
	if (!live) {
		Widget::onButton(e);
		return;
	}
	Widget::onButton(e);
	if (!e.isPropagating() || e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
		return;
	if (askBox.contains(e.pos)) {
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
	else if (exportBox.contains(e.pos)) {
		if (onExport)
			onExport();
		e.consume(this);
	}
	else if (expandBox.contains(e.pos)) {
		if (onExpand)
			onExpand();
		e.consume(this);
	}
}


EngineerPanel::EngineerPanel() {
	face = new EngineerFace;
	face->floating = true;
	addChild(face);
}


void EngineerPanel::step() {
	if (face) {
		face->box.pos = Vec(1.f, 1.f);
		face->box.size = Vec(std::max(0.f, box.size.x - 2.f), std::max(0.f, box.size.y - 2.f));
	}
	Widget::step();
}


void EngineerPanel::draw(const DrawArgs& args) {
	nvgBeginPath(args.vg);
	nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
	nvgFillColor(args.vg, NOTES_BG);
	nvgFill(args.vg);
	nvgStrokeColor(args.vg, TEXT_MUTED);
	nvgStrokeWidth(args.vg, 1.f);
	nvgStroke(args.vg);
	Widget::draw(args);
}


void EngineerPanel::onHoverScroll(const HoverScrollEvent& e) {
	Widget::onHoverScroll(e);
	if (!e.isConsumed())
		e.consume(this);
}

} // namespace studio_engineer
