#include "Transcript.hpp"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <regex>

#include <app/AnalysisContext.hpp>
#include "Icons.hpp"


using namespace rack;

namespace studio_engineer {

namespace {

bool isTranscriptWordByte(unsigned char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}


static bool parseModuleRefAt(const std::string& text, size_t openPos, size_t* refStart, size_t* refEnd, int64_t* moduleId) {
	static const std::string needle = "(module ";
	if (openPos >= text.size() || text.compare(openPos, needle.size(), needle) != 0)
		return false;
	size_t numberStart = openPos + needle.size();
	size_t numberEnd = numberStart;
	while (numberEnd < text.size() && text[numberEnd] >= '0' && text[numberEnd] <= '9')
		numberEnd++;
	if (numberEnd == numberStart || numberEnd >= text.size() || text[numberEnd] != ')')
		return false;
	*moduleId = std::strtoll(text.substr(numberStart, numberEnd - numberStart).c_str(), NULL, 10);
	if (*moduleId < 0)
		return false;
	*refEnd = numberEnd + 1;

	// Include the module name before "(module N)" so the chip covers Name (module N).
	size_t start = openPos;
	while (start > 0 && (text[start - 1] == ' ' || text[start - 1] == '\t'))
		start--;
	size_t nameEnd = start;
	while (start > 0) {
		unsigned char prev = (unsigned char) text[start - 1];
		if (isTranscriptWordByte(prev) || prev == '-' || prev == '/') {
			start--;
			continue;
		}
		if (prev == ' ' && start > 1 && isTranscriptWordByte((unsigned char) text[start - 2])) {
			start--;
			continue;
		}
		break;
	}
	while (start < nameEnd && (text[start] == ' ' || text[start] == '\t'))
		start++;
	*refStart = (start < openPos) ? start : openPos;
	return true;
}


struct TranscriptCopyItem : ui::MenuItem {
	WeakPtr<Transcript> transcript;
	void onAction(const ActionEvent& e) override {
		if (!transcript)
			return;
		transcript->copySelection();
		if (APP->event)
			APP->event->setSelectedWidget(transcript);
	}
};


struct TranscriptSelectAllItem : ui::MenuItem {
	WeakPtr<Transcript> transcript;
	void onAction(const ActionEvent& e) override {
		if (!transcript)
			return;
		transcript->selectAll();
		if (APP->event)
			APP->event->setSelectedWidget(transcript);
	}
};


struct TranscriptCopyAllItem : ui::MenuItem {
	WeakPtr<Transcript> transcript;
	void onAction(const ActionEvent& e) override {
		if (!transcript)
			return;
		transcript->copyAllVisible();
		if (APP->event)
			APP->event->setSelectedWidget(transcript);
	}
};

} // namespace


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
	int curRev = revision ? *revision : 0;
	int curLayoutRev = layoutRevision ? *layoutRevision : 0;
	bool contentChanged = cachedLinesPtr != lines || cachedRevision != curRev || cachedLayoutRevision != curLayoutRev;

	hits.clear();
	copyHits.clear();
	moduleRefHits.clear();
	plainText.clear();
	visualRows.clear();
	cachedRules.clear();
	cachedMarks.clear();

	cachedLinesPtr = lines;
	cachedRevision = curRev;
	cachedLayoutRevision = curLayoutRev;
	cachedWidth = width;

	if (contentChanged)
		clearSelection();

	if (!lines || lines->empty()) {
		cachedContentH = 28.f;
		layoutValid = true;
		return;
	}

	bool fontOk = false;
	float lineh = NOTES_FONT_SIZE;
	float rowStep = NOTES_FONT_SIZE * 1.25f;
	if (vg) {
		nvgSave(vg);
		fontOk = prepareNotes(vg);
		if (fontOk) {
			nvgTextMetrics(vg, NULL, NULL, &lineh);
			rowStep = lineh * 1.25f;
		}
	}

	auto emitBlock = [&](const std::string& text, float x, float startY, float maxW, NVGcolor color, bool bold) -> float {
		if (!plainText.empty())
			plainText.push_back('\n');
		size_t blockStart = plainText.size();
		plainText += text;
		size_t blockEnd = plainText.size();

		if (text.empty())
			return NOTES_FONT_SIZE;

		if (!fontOk) {
			VisualRow vr;
			vr.x = x;
			vr.y = startY;
			vr.width = maxW;
			vr.height = rowStep;
			vr.textStart = blockStart;
			vr.textEnd = blockEnd;
			vr.blockStart = blockStart;
			vr.blockEnd = blockEnd;
			vr.bold = bold;
			vr.color = color;
			visualRows.push_back(vr);
			return NOTES_FONT_SIZE;
		}

		const char* base = text.c_str();
		const char* p = base;
		const char* end = base + text.size();
		NVGtextRow rows[4];
		int nrows = 0;
		int count = 0;
		float curY = startY;

		while ((nrows = nvgTextBreakLines(vg, p, end, std::max(8.f, maxW), rows, 4))) {
			for (int r = 0; r < nrows; r++) {
				VisualRow vr;
				vr.x = x;
				vr.y = curY;
				vr.width = rows[r].width;
				vr.height = rowStep;
				vr.textStart = blockStart + (size_t) (rows[r].start - base);
				vr.textEnd = blockStart + (size_t) (rows[r].end - base);
				vr.blockStart = blockStart;
				vr.blockEnd = blockEnd;
				vr.bold = bold;
				vr.color = color;
				visualRows.push_back(vr);
				curY += rowStep;
				count++;
			}
			if (rows[nrows - 1].next <= p)
				break;
			p = rows[nrows - 1].next;
		}

		if (count == 0)
			return NOTES_FONT_SIZE;
		return std::max(NOTES_FONT_SIZE, (float) (count - 1) * rowStep + lineh);
	};

	float y = 6.f;
	float contentW = std::max(40.f, width - 12.f);

	for (int i = 0; i < (int) lines->size(); i++) {
		const ChatLine& line = (*lines)[i];

		if (!line.chain) {
			float textW = std::max(20.f, contentW - 4.f);
			float textH = emitBlock(line.text, 8.f, y, textW, TEXT_TITLE, line.user);
			y += textH + 8.f;
			continue;
		}

		if (!fontOk) {
			y += 18.f * (1.f + (line.open ? (float) line.steps.size() : 0.f));
			y += 6.f;
			continue;
		}

		float textW = std::max(20.f, contentW - 16.f);
		float bodyW = std::max(20.f, contentW - 30.f);
		std::string summary = line.summary.empty() ? "The request is in progress." : line.summary;
		NVGcolor summaryTone = summaryColor(line.summaryState);

		CachedMark summaryMark;
		summaryMark.x = 8.f;
		summaryMark.y = y;
		summaryMark.state = line.summaryState;
		summaryMark.open = line.open;
		summaryMark.summary = true;
		summaryMark.color = summaryTone;
		summaryMark.copyBox = math::Rect(math::Vec(contentW - 18.f, y - 1.f), math::Vec(14.f, 14.f));
		cachedMarks.push_back(summaryMark);
		CopyHit copyHit;
		copyHit.line = i;
		copyHit.box = summaryMark.copyBox;
		copyHits.push_back(copyHit);

		float summaryH = emitBlock(summary, 8.f + 14.f, y + 1.f, textW - 20.f, summaryTone, false);
		float rowH = std::max(16.f, summaryH);

		ChainHit summaryHit;
		summaryHit.line = i;
		summaryHit.step = -1;
		summaryHit.markRightX = 8.f + 14.f;
		summaryHit.box = math::Rect(math::Vec(8.f, y), math::Vec(contentW, rowH));
		hits.push_back(summaryHit);

		y += rowH + 3.f;
		if (line.open && !line.steps.empty()) {
			float ruleTop = y;
			for (int s = 0; s < (int) line.steps.size(); s++) {
				const ChainStep& step = line.steps[s];
				NVGcolor titleTone = stepTitleColor(step.state);
				NVGcolor markTone = step.state == STEP_WAIT || step.state == STEP_RUN ? TEXT_MUTED : titleTone;

				CachedMark stepMark;
				stepMark.x = 8.f + 14.f;
				stepMark.y = y;
				stepMark.state = step.state;
				stepMark.open = step.open;
				stepMark.summary = false;
				stepMark.color = markTone;
				cachedMarks.push_back(stepMark);

				float titleH = emitBlock(step.title, 8.f + 28.f, y + 1.f, bodyW, titleTone, false);
				float stepH = std::max(16.f, titleH);
				if (!step.detail.empty()) {
					ChainHit stepHit;
					stepHit.line = i;
					stepHit.step = s;
					stepHit.markRightX = 8.f + 28.f;
					stepHit.box = math::Rect(math::Vec(8.f, y), math::Vec(contentW, stepH));
					hits.push_back(stepHit);
				}
				y += stepH + 2.f;
				if (step.open && !step.detail.empty()) {
					float detailH = emitBlock(step.detail, 8.f + 28.f, y, bodyW, stepDetailColor(step), false);
					y += detailH + 4.f;
				}
			}
			CachedRule rule;
			rule.x = 8.f + 10.f;
			rule.top = ruleTop;
			rule.bottom = std::max(ruleTop, y - 6.f);
			cachedRules.push_back(rule);
		}
		y += 6.f;
	}

	if (vg)
		nvgRestore(vg);

	if (fontOk && vg && !plainText.empty()) {
		for (size_t openPos = 0; openPos < plainText.size(); openPos++) {
			if (plainText[openPos] != '(')
				continue;
			size_t refStart = 0;
			size_t refEnd = 0;
			int64_t moduleId = -1;
			if (!parseModuleRefAt(plainText, openPos, &refStart, &refEnd, &moduleId))
				continue;
			for (const VisualRow& row : visualRows) {
				if (refEnd <= row.textStart || refStart >= row.textEnd)
					continue;
				size_t segStart = std::max(refStart, row.textStart);
				size_t segEnd = std::min(refEnd, row.textEnd);
				if (segEnd <= segStart)
					continue;
				const char* base = plainText.c_str() + row.textStart;
				float x0 = row.x;
				if (segStart > row.textStart)
					x0 += nvgTextBounds(vg, 0.f, 0.f, base, plainText.c_str() + segStart, NULL);
				float x1 = row.x + row.width;
				if (segEnd < row.textEnd)
					x1 = row.x + nvgTextBounds(vg, 0.f, 0.f, base, plainText.c_str() + segEnd, NULL);
				ModuleRefHit hit;
				hit.moduleId = moduleId;
				hit.box = math::Rect(math::Vec(x0 - 1.f, row.y - 1.f), math::Vec(std::max(3.f, x1 - x0 + 2.f), row.height));
				moduleRefHits.push_back(hit);
			}
			openPos = refEnd - 1;
		}
	}

	cachedContentH = y + 4.f;
	layoutValid = fontOk;
	clampSelection();
}


void Transcript::clampSelection() {
	size_t len = plainText.size();
	if (selAnchor > len)
		selAnchor = len;
	if (selCursor > len)
		selCursor = len;
}


bool Transcript::hasSelection() const {
	return selAnchor != selCursor && !plainText.empty();
}


std::string Transcript::selectedText() const {
	if (!hasSelection())
		return "";
	size_t a = std::min(selAnchor, plainText.size());
	size_t b = std::min(selCursor, plainText.size());
	if (a > b)
		std::swap(a, b);
	return plainText.substr(a, b - a);
}


void Transcript::copySelection() const {
	if (!APP->window || !APP->window->win || !hasSelection())
		return;
	std::string text = selectedText();
	if (!text.empty())
		glfwSetClipboardString(APP->window->win, text.c_str());
}


void Transcript::copyAllVisible() const {
	if (!APP->window || !APP->window->win || plainText.empty())
		return;
	glfwSetClipboardString(APP->window->win, plainText.c_str());
}


void Transcript::selectAll() {
	selAnchor = 0;
	selCursor = plainText.size();
}


void Transcript::clearSelection() {
	selAnchor = 0;
	selCursor = 0;
}


void Transcript::selectWordAt(size_t pos) {
	int len = (int) plainText.size();
	if (len == 0) {
		clearSelection();
		return;
	}
	int p = math::clamp((int) pos, 0, len);
	if (p == len && p > 0)
		p = string::UTF8PrevCodepoint(plainText, p);
	if (plainText[p] == '\n') {
		selAnchor = selCursor = (size_t) p;
		return;
	}
	bool word = isTranscriptWordByte((unsigned char) plainText[p]);
	int start = p;
	while (start > 0) {
		int prev = string::UTF8PrevCodepoint(plainText, start);
		if (plainText[prev] == '\n' || isTranscriptWordByte((unsigned char) plainText[prev]) != word)
			break;
		start = prev;
	}
	int end = string::UTF8NextCodepoint(plainText, p);
	while (end < len && plainText[end] != '\n' && isTranscriptWordByte((unsigned char) plainText[end]) == word)
		end = string::UTF8NextCodepoint(plainText, end);
	selAnchor = (size_t) start;
	selCursor = (size_t) end;
}


void Transcript::selectBlockAt(size_t pos) {
	if (visualRows.empty()) {
		clearSelection();
		return;
	}
	for (const VisualRow& row : visualRows) {
		if (pos >= row.blockStart && pos <= row.blockEnd) {
			selAnchor = row.blockStart;
			selCursor = row.blockEnd;
			return;
		}
	}
	selectAll();
}


size_t Transcript::textIndexAt(math::Vec pos) const {
	if (visualRows.empty() || plainText.empty())
		return 0;

	if (pos.y < visualRows.front().y)
		return 0;
	if (pos.y >= visualRows.back().y + visualRows.back().height)
		return plainText.size();

	const VisualRow* targetRow = &visualRows.front();
	float bestDist = 1e9f;
	for (const VisualRow& row : visualRows) {
		if (pos.y >= row.y && pos.y < row.y + row.height) {
			targetRow = &row;
			break;
		}
		float midY = row.y + row.height * 0.5f;
		float dist = std::fabs(pos.y - midY);
		if (dist < bestDist) {
			bestDist = dist;
			targetRow = &row;
		}
	}

	if (targetRow->textEnd <= targetRow->textStart)
		return targetRow->textStart;
	if (pos.x <= targetRow->x)
		return targetRow->textStart;
	if (pos.x >= targetRow->x + targetRow->width)
		return targetRow->textEnd;

	if (!APP->window || !APP->window->vg)
		return targetRow->textStart;

	NVGcontext* vg = APP->window->vg;
	nvgSave(vg);
	if (!prepareNotes(vg)) {
		nvgRestore(vg);
		return targetRow->textStart;
	}
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);

	const char* start = plainText.c_str() + targetRow->textStart;
	const char* end = plainText.c_str() + targetRow->textEnd;
	size_t byteLen = targetRow->textEnd - targetRow->textStart;
	std::vector<NVGglyphPosition> glyphs(byteLen + 1);
	int nglyphs = nvgTextGlyphPositions(vg, 0.f, 0.f, start, end, glyphs.data(), (int) glyphs.size());
	float targetX = pos.x - targetRow->x;
	size_t best = targetRow->textEnd;
	for (int i = 0; i < nglyphs; i++) {
		float startX = glyphs[i].x;
		float endX = (i + 1 < nglyphs) ? glyphs[i + 1].x : targetRow->width;
		float midX = 0.5f * (startX + endX);
		if (targetX < midX) {
			best = targetRow->textStart + (size_t) (glyphs[i].str - start);
			break;
		}
	}
	nvgRestore(vg);
	return std::min(best, plainText.size());
}


void Transcript::createContextMenu() {
	ui::Menu* menu = createMenu();

	TranscriptCopyItem* copyItem = new TranscriptCopyItem;
	copyItem->text = "Copy";
	copyItem->rightText = widget::getKeyCommandName(GLFW_KEY_C, RACK_MOD_CTRL);
	copyItem->disabled = !hasSelection();
	copyItem->transcript = this;
	menu->addChild(copyItem);

	TranscriptSelectAllItem* selectAllItem = new TranscriptSelectAllItem;
	selectAllItem->text = "Select all";
	selectAllItem->rightText = widget::getKeyCommandName(GLFW_KEY_A, RACK_MOD_CTRL);
	selectAllItem->disabled = plainText.empty();
	selectAllItem->transcript = this;
	menu->addChild(selectAllItem);

	TranscriptCopyAllItem* copyAllItem = new TranscriptCopyAllItem;
	copyAllItem->text = "Copy all";
	copyAllItem->disabled = plainText.empty();
	copyAllItem->transcript = this;
	menu->addChild(copyAllItem);
}


void Transcript::updateHoveredModule(math::Vec pos) {
	int64_t nextId = -1;
	for (const ModuleRefHit& hit : moduleRefHits) {
		if (hit.box.contains(pos)) {
			nextId = hit.moduleId;
			break;
		}
	}
	if (nextId == hoveredModuleId)
		return;
	hoveredModuleId = nextId;
	if (hoveredModuleId >= 0)
		app::setHoveredAnalysisModule(hoveredModuleId);
	else
		app::clearHoveredAnalysisModule();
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


void Transcript::onHover(const HoverEvent& e) {
	updateHoveredModule(e.pos);
	Widget::onHover(e);
}


void Transcript::onLeave(const LeaveEvent& e) {
	hoveredModuleId = -1;
	app::clearHoveredAnalysisModule();
	Widget::onLeave(e);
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

	// Draw vertical chain rules.
	if (!cachedRules.empty()) {
		NVGcolor ruleTone = TEXT_MUTED;
		ruleTone.a = 0.45f;
		nvgStrokeColor(args.vg, ruleTone);
		nvgStrokeWidth(args.vg, 1.f);
		for (const CachedRule& rule : cachedRules) {
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, rule.x, rule.top);
			nvgLineTo(args.vg, rule.x, rule.bottom);
			nvgStroke(args.vg);
		}
	}

	// Draw summary and step status marks.
	for (const CachedMark& mark : cachedMarks) {
		drawStepMark(args.vg, mark.x, mark.y, mark.state, mark.open, mark.summary, mark.color);
		if (mark.summary)
			drawCopyIcon(args.vg, mark.copyBox, TEXT_MUTED, false);
	}

	// Draw text selection highlight behind glyphs.
	if (hasSelection()) {
		size_t selMin = std::min(selAnchor, selCursor);
		size_t selMax = std::max(selAnchor, selCursor);
		bool focused = APP->event && this == APP->event->selectedWidget;
		NVGcolor fill = TEXT_TITLE;
		fill.a = focused ? 0.24f : 0.14f;
		nvgFillColor(args.vg, fill);
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);

		for (const VisualRow& row : visualRows) {
			if (row.textEnd > row.textStart) {
				if (selMax <= row.textStart || selMin >= row.textEnd)
					continue;
				const char* base = plainText.c_str() + row.textStart;
				size_t s0 = std::max(selMin, row.textStart);
				size_t s1 = std::min(selMax, row.textEnd);
				float x0 = row.x;
				if (s0 > row.textStart)
					x0 += nvgTextBounds(args.vg, 0.f, 0.f, base, plainText.c_str() + s0, NULL);
				float x1 = row.x + row.width;
				if (s1 < row.textEnd)
					x1 = row.x + nvgTextBounds(args.vg, 0.f, 0.f, base, plainText.c_str() + s1, NULL);
				else if (selMax > row.textEnd)
					x1 += 4.f;
				nvgBeginPath(args.vg);
				nvgRect(args.vg, x0, row.y - 1.f, std::max(2.f, x1 - x0), row.height);
				nvgFill(args.vg);
			}
			else if (selMin < row.textStart && selMax > row.textEnd) {
				nvgBeginPath(args.vg);
				nvgRect(args.vg, row.x, row.y - 1.f, 4.f, row.height);
				nvgFill(args.vg);
			}
		}
	}

	// Draw wrapped text rows. Module refs render as inline blue chips.
	nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
	NVGcolor chipFill = nvgRGB(0x26, 0x4f, 0x78);
	NVGcolor chipFillHover = nvgRGB(0x3a, 0x6f, 0x9e);
	NVGcolor chipLabel = nvgRGB(0x9c, 0xdc, 0xfe);
	for (const VisualRow& row : visualRows) {
		if (row.textEnd <= row.textStart)
			continue;

		struct Seg {
			size_t a = 0;
			size_t b = 0;
			int64_t moduleId = -1;
		};
		std::vector<Seg> segs;

		// Build char ranges for this row from module refs that overlap the row text.
		std::vector<std::pair<size_t, size_t>> chipRanges;
		std::vector<int64_t> chipIds;
		for (size_t openPos = row.textStart; openPos < row.textEnd; openPos++) {
			if (plainText[openPos] != '(')
				continue;
			size_t refStart = 0;
			size_t refEnd = 0;
			int64_t moduleId = -1;
			if (!parseModuleRefAt(plainText, openPos, &refStart, &refEnd, &moduleId))
				continue;
			size_t a = std::max(refStart, row.textStart);
			size_t b = std::min(refEnd, row.textEnd);
			if (b > a) {
				chipRanges.push_back({a, b});
				chipIds.push_back(moduleId);
			}
			openPos = refEnd - 1;
		}

		size_t cursor = row.textStart;
		auto flushPlain = [&](size_t a, size_t b) {
			if (b <= a)
				return;
			Seg s;
			s.a = a;
			s.b = b;
			s.moduleId = -1;
			segs.push_back(s);
		};
		for (size_t i = 0; i < chipRanges.size(); i++) {
			flushPlain(cursor, chipRanges[i].first);
			Seg s;
			s.a = chipRanges[i].first;
			s.b = chipRanges[i].second;
			s.moduleId = chipIds[i];
			segs.push_back(s);
			cursor = chipRanges[i].second;
		}
		flushPlain(cursor, row.textEnd);

		float x = row.x;
		const char* base = plainText.c_str();
		for (const Seg& seg : segs) {
			float w = nvgTextBounds(args.vg, 0.f, 0.f, base + seg.a, base + seg.b, NULL);
			if (seg.moduleId >= 0) {
				bool hovered = seg.moduleId == hoveredModuleId;
				float h = std::max(14.f, row.height - 1.f);
				float y = row.y - 1.f;
				nvgBeginPath(args.vg);
				nvgRoundedRect(args.vg, x - 1.f, y, w + 2.f, h, h * 0.45f);
				nvgFillColor(args.vg, hovered ? chipFillHover : chipFill);
				nvgFill(args.vg);
				nvgFillColor(args.vg, chipLabel);
				nvgText(args.vg, x, row.y, base + seg.a, base + seg.b);
			}
			else {
				nvgFillColor(args.vg, row.color);
				nvgText(args.vg, x, row.y, base + seg.a, base + seg.b);
				if (row.bold)
					nvgText(args.vg, x + 0.7f, row.y, base + seg.a, base + seg.b);
			}
			x += w;
		}
	}

	nvgRestore(args.vg);
}


void Transcript::onButton(const ButtonEvent& e) {
	if (!lines || lines->empty())
		return;

	if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
		if (!plainText.empty()) {
			createContextMenu();
			e.consume(this);
		}
		return;
	}

	if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
		for (const CopyHit& hit : copyHits) {
			if (hit.box.contains(e.pos)) {
				if (onCopyLine)
					onCopyLine(hit.line);
				e.consume(this);
				return;
			}
		}
		clampSelection();
		pressPos = e.pos;
		dragMoved = false;
		suppressToggleOnRelease = false;
		pressHitLine = -1;
		pressHitStep = -1;
		bool onMark = false;
		for (const ChainHit& hit : hits) {
			if (hit.box.contains(e.pos)) {
				pressHitLine = hit.line;
				pressHitStep = hit.step;
				onMark = e.pos.x <= hit.markRightX;
				break;
			}
		}

		double now = system::getTime();
		if (now - lastDoubleClickTime <= 0.35) {
			selectBlockAt(textIndexAt(e.pos));
			lastDoubleClickTime = -10.0;
			suppressToggleOnRelease = true;
			draggingSelect = false;
		}
		else if (e.mods & GLFW_MOD_SHIFT) {
			selCursor = textIndexAt(e.pos);
			suppressToggleOnRelease = true;
			draggingSelect = true;
		}
		else {
			bool hadSelection = hasSelection();
			size_t idx = textIndexAt(e.pos);
			selAnchor = selCursor = idx;
			if (hadSelection && !onMark)
				suppressToggleOnRelease = true;
			draggingSelect = true;
		}
		e.consume(this);
		return;
	}

	if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
		e.consume(this);
		return;
	}
}


void Transcript::onDoubleClick(const DoubleClickEvent& e) {
	if (plainText.empty())
		return;
	selectWordAt(textIndexAt(pressPos));
	lastDoubleClickTime = system::getTime();
	suppressToggleOnRelease = true;
	draggingSelect = false;
}


void Transcript::onDragMove(const DragMoveEvent& e) {
	if (!draggingSelect || e.button != GLFW_MOUSE_BUTTON_LEFT || !APP->scene)
		return;
	float zoom = getRelativeZoom(NULL);
	if (!(zoom > 0.f) || !std::isfinite(zoom))
		zoom = 1.f;
	math::Vec localPos = APP->scene->getMousePos().minus(getRelativeOffset(math::Vec(0.f, 0.f), NULL)).div(zoom);
	if (!dragMoved && localPos.minus(pressPos).norm() >= 3.f)
		dragMoved = true;
	if (!dragMoved)
		return;

	selCursor = textIndexAt(localPos);

	// Auto-scroll parent ScrollWidget when dragging near top or bottom edge.
	if (ui::ScrollWidget* scroll = dynamic_cast<ui::ScrollWidget*>(parent ? parent->parent : NULL)) {
		float viewTop = scroll->offset.y;
		float viewBottom = scroll->offset.y + scroll->box.size.y;
		math::Rect bound = scroll->getContainerOffsetBound();
		float minY = bound.pos.y;
		float maxY = bound.pos.y + std::max(0.f, bound.size.y);
		if (localPos.y < viewTop + 12.f)
			scroll->offset.y = math::clamp(scroll->offset.y - 12.f, minY, maxY);
		else if (localPos.y > viewBottom - 12.f)
			scroll->offset.y = math::clamp(scroll->offset.y + 12.f, minY, maxY);
	}
}


void Transcript::onDragEnd(const DragEndEvent& e) {
	bool shouldToggle = !dragMoved && !suppressToggleOnRelease && pressHitLine >= 0;
	int toggleLine = pressHitLine;
	int toggleStep = pressHitStep;
	draggingSelect = false;
	dragMoved = false;
	suppressToggleOnRelease = false;
	pressHitLine = -1;
	pressHitStep = -1;
	if (shouldToggle && onToggle)
		onToggle(toggleLine, toggleStep);
}


void Transcript::onSelectKey(const SelectKeyEvent& e) {
	if (e.isKeyCommand(GLFW_KEY_Q, RACK_MOD_CTRL))
		return;
	if (e.action != GLFW_PRESS && e.action != GLFW_REPEAT)
		return;

	if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
		if (hasSelection()) {
			copySelection();
			e.consume(this);
		}
		return;
	}
	if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
		if (!plainText.empty()) {
			selectAll();
			e.consume(this);
		}
		return;
	}
	if (e.key == GLFW_KEY_ESCAPE) {
		clearSelection();
		if (APP->event)
			APP->event->setSelectedWidget(NULL);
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
