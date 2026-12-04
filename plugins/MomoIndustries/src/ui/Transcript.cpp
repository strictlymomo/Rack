#include "Transcript.hpp"

#include <algorithm>
#include <cmath>

#include "Icons.hpp"


using namespace rack;

namespace studio_engineer {

bool Transcript::isLayoutDirty(float width) const {
	int curRev = revision ? *revision : 0;
	int curLayoutRev = layoutRevision ? *layoutRevision : 0;
	return !layoutValid
		|| cachedLinesPtr != lines
		|| cachedRevision != curRev
		|| cachedLayoutRevision != curLayoutRev
		|| std::fabs(width - cachedWidth) > 0.5f;
}


void Transcript::rebuildLayout(NVGcontext* vg, float width) {
	hits.clear();
	cachedLines.clear();
	cachedLinesPtr = lines;
	cachedRevision = revision ? *revision : 0;
	cachedLayoutRevision = layoutRevision ? *layoutRevision : 0;
	cachedWidth = width;

	if (!lines || lines->empty()) {
		cachedContentH = 28.f;
		layoutValid = true;
		return;
	}

	bool fontOk = false;
	if (vg) {
		nvgSave(vg);
		fontOk = prepareNotes(vg);
	}

	float y = 6.f;
	float contentW = std::max(40.f, width - 12.f);
	cachedLines.reserve(lines->size());

	for (int i = 0; i < (int) lines->size(); i++) {
		const ChatLine& line = (*lines)[i];
		CachedLineLayout item;
		item.chain = line.chain;
		item.y = y;

		if (!line.chain) {
			item.textW = std::max(20.f, contentW - 4.f);
			float textH = fontOk ? notesTextHeight(vg, item.textW, line.text) : NOTES_FONT_SIZE;
			y += textH + 8.f;
			cachedLines.push_back(item);
			continue;
		}

		if (!fontOk) {
			y += 18.f * (1.f + (line.open ? (float) line.steps.size() : 0.f));
			y += 6.f;
			cachedLines.push_back(item);
			continue;
		}

		item.textW = std::max(20.f, contentW - 16.f);
		item.bodyW = std::max(20.f, contentW - 30.f);
		std::string summary = line.summary.empty() ? "The request is in progress." : line.summary;
		float summaryH = notesTextHeight(vg, item.textW, summary);
		float rowH = std::max(16.f, summaryH);

		ChainHit summaryHit;
		summaryHit.line = i;
		summaryHit.step = -1;
		summaryHit.box = math::Rect(math::Vec(8.f, y), math::Vec(contentW, rowH));
		hits.push_back(summaryHit);

		y += rowH + 3.f;
		if (line.open) {
			item.ruleTop = y;
			item.steps.reserve(line.steps.size());
			for (int s = 0; s < (int) line.steps.size(); s++) {
				const ChainStep& step = line.steps[s];
				CachedStepLayout cs;
				cs.y = y;
				float titleH = notesTextHeight(vg, item.bodyW, step.title);
				cs.stepH = std::max(16.f, titleH);
				if (!step.detail.empty()) {
					ChainHit stepHit;
					stepHit.line = i;
					stepHit.step = s;
					stepHit.box = math::Rect(math::Vec(8.f, y), math::Vec(contentW, cs.stepH));
					hits.push_back(stepHit);
				}
				y += cs.stepH + 2.f;
				if (step.open && !step.detail.empty()) {
					cs.detailY = y;
					float detailH = notesTextHeight(vg, item.bodyW, step.detail);
					y += detailH + 4.f;
				}
				item.steps.push_back(cs);
			}
			item.ruleBottom = std::max(item.ruleTop, y - 6.f);
		}
		y += 6.f;
		cachedLines.push_back(item);
	}

	if (vg)
		nvgRestore(vg);

	cachedContentH = y + 4.f;
	layoutValid = fontOk;
}


void Transcript::step() {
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
	if (isLayoutDirty(box.size.x) && APP->window && APP->window->vg)
		rebuildLayout(APP->window->vg, box.size.x);
	box.size.y = std::max(cachedContentH, viewH);
}


void Transcript::draw(const DrawArgs& args) {
	if (isLayoutDirty(box.size.x))
		rebuildLayout(args.vg, box.size.x);

	nvgSave(args.vg);
	bool fontOk = prepareNotes(args.vg);
	if (!fontOk) {
		nvgRestore(args.vg);
		return;
	}

	if (!lines || lines->empty()) {
		nvgFillColor(args.vg, TEXT_MUTED);
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
		nvgText(args.vg, 8.f, 8.f, "The transcript is empty.", NULL);
		nvgRestore(args.vg);
		return;
	}

	size_t count = std::min(lines->size(), cachedLines.size());
	for (size_t i = 0; i < count; i++) {
		const ChatLine& line = (*lines)[i];
		const CachedLineLayout& item = cachedLines[i];
		if (!line.chain) {
			nvgFillColor(args.vg, TEXT_TITLE);
			nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
			nvgTextBox(args.vg, 8.f, item.y, item.textW, line.text.c_str(), NULL);
			continue;
		}

		std::string summary = line.summary.empty() ? "The request is in progress." : line.summary;
		NVGcolor summaryTone = summaryColor(line.summaryState);
		drawStepMark(args.vg, 8.f, item.y, line.summaryState, line.open, true, summaryTone);
		nvgFillColor(args.vg, summaryTone);
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
		nvgTextBox(args.vg, 8.f + 14.f, item.y + 1.f, item.textW, summary.c_str(), NULL);

		if (!line.open || line.steps.empty())
			continue;

		NVGcolor rule = TEXT_MUTED;
		rule.a = 0.45f;
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 8.f + 10.f, item.ruleTop);
		nvgLineTo(args.vg, 8.f + 10.f, item.ruleBottom);
		nvgStrokeColor(args.vg, rule);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStroke(args.vg);

		size_t stepCount = std::min(line.steps.size(), item.steps.size());
		for (size_t s = 0; s < stepCount; s++) {
			const ChainStep& step = line.steps[s];
			const CachedStepLayout& cs = item.steps[s];
			NVGcolor mark = step.state == STEP_WAIT || step.state == STEP_RUN ? TEXT_MUTED : stepTitleColor(step.state);
			drawStepMark(args.vg, 8.f + 14.f, cs.y, step.state, step.open, false, mark);
			nvgFillColor(args.vg, stepTitleColor(step.state));
			nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
			nvgTextBox(args.vg, 8.f + 28.f, cs.y + 1.f, item.bodyW, step.title.c_str(), NULL);
			if (step.open && !step.detail.empty()) {
				nvgFillColor(args.vg, TEXT_DETAIL);
				nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
				nvgTextBox(args.vg, 8.f + 28.f, cs.detailY, item.bodyW, step.detail.c_str(), NULL);
			}
		}
	}

	nvgRestore(args.vg);
}


void Transcript::onButton(const ButtonEvent& e) {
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


Conversation::Conversation() {
	transcript = new Transcript;
	container->addChild(transcript);
}


void Conversation::step() {
	ScrollWidget::step();
	if (transcript && transcript->forcePin) {
		math::Rect bound = getContainerOffsetBound();
		offset.y = bound.pos.y + std::max(0.f, bound.size.y);
		container->box.pos = offset.neg().round();
		transcript->forcePin = false;
	}
}

} // namespace studio_engineer
