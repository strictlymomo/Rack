#include "Icons.hpp"

#include <algorithm>


using namespace rack;

namespace studio_engineer {

const NVGcolor TEXT_TITLE = nvgRGB(0xf4, 0xf4, 0xf5);
const NVGcolor TEXT_DETAIL = nvgRGB(0xa1, 0xa1, 0xaa);
const NVGcolor TEXT_MUTED = nvgRGB(0x71, 0x71, 0x7a);
const NVGcolor TEXT_FAIL = nvgRGB(0xc4, 0x7a, 0x7a);
const NVGcolor NOTES_BG = nvgRGB(0x00, 0x00, 0x00);


bool prepareNotes(NVGcontext* vg) {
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


NVGcolor summaryColor(StepState state) {
	if (state == STEP_FAIL)
		return TEXT_FAIL;
	if (state == STEP_RUN || state == STEP_WAIT)
		return TEXT_MUTED;
	return TEXT_DETAIL;
}


NVGcolor stepTitleColor(StepState state) {
	if (state == STEP_FAIL)
		return TEXT_FAIL;
	if (state == STEP_RUN || state == STEP_WAIT)
		return TEXT_MUTED;
	return TEXT_DETAIL;
}


NVGcolor stepDetailColor(const ChainStep& step) {
	if (step.kind == STEP_KIND_PLAN || step.kind == STEP_KIND_RESEARCH)
		return TEXT_TITLE;
	if (step.kind == STEP_KIND_ERROR || step.state == STEP_FAIL)
		return TEXT_TITLE;
	return TEXT_MUTED;
}


float notesTextHeight(NVGcontext* vg, float width, const std::string& text) {
	if (text.empty())
		return NOTES_FONT_SIZE;
	float bounds[4];
	nvgTextBoxBounds(vg, 0.f, 0.f, std::max(8.f, width), text.c_str(), NULL, bounds);
	return std::max(NOTES_FONT_SIZE, bounds[3] - bounds[1]);
}


float notesTextWidth(NVGcontext* vg, const char* text) {
	if (!text || !text[0])
		return 0.f;
	float bounds[4];
	nvgTextBounds(vg, 0.f, 0.f, text, NULL, bounds);
	return bounds[2] - bounds[0];
}


void drawStepMark(NVGcontext* vg, float x, float y, StepState state, bool open, bool summary, NVGcolor color) {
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


// Lucide expand: four corners move outward. Lucide x: two strokes.
// Drawn in NanoVG so the module and the floating panel share one glyph.
void drawCornerIcon(NVGcontext* vg, math::Rect box, NVGcolor color, bool closeIcon) {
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
void drawCopyIcon(NVGcontext* vg, math::Rect box, NVGcolor color, bool checked) {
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

} // namespace studio_engineer
