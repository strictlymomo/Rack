#include "PromptField.hpp"

#include <algorithm>
#include <cmath>

#include "Icons.hpp"


using namespace rack;

namespace studio_engineer {

void PromptField::showCaret() {
	caretEpoch = system::getTime();
}


bool PromptField::caretVisible() const {
	if (!APP->event || this != APP->event->selectedWidget)
		return false;
	double elapsed = system::getTime() - caretEpoch;
	if (elapsed < 0.0)
		elapsed = 0.0;
	return std::fmod(elapsed, 1.0) < 0.5;
}


void PromptField::clampIndices() {
	int len = (int) text.size();
	cursor = math::clamp(cursor, 0, len);
	selection = math::clamp(selection, 0, len);
}


bool PromptField::isWordByte(unsigned char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}


bool PromptField::isChipMarkAt(const std::string& text, int bytePos) {
	if (bytePos < 0 || bytePos + CHIP_MARK_BYTES > (int) text.size())
		return false;
	return text.compare(bytePos, CHIP_MARK_BYTES, CHIP_MARK) == 0;
}


int PromptField::chipCountBefore(int bytePos) const {
	int count = 0;
	int i = 0;
	int end = math::clamp(bytePos, 0, (int) text.size());
	while (i < end) {
		if (isChipMarkAt(text, i)) {
			count++;
			i += CHIP_MARK_BYTES;
			continue;
		}
		i = string::UTF8NextCodepoint(text, i);
	}
	return count;
}


int PromptField::chipIndexAt(int bytePos) const {
	if (!isChipMarkAt(text, bytePos))
		return -1;
	int index = chipCountBefore(bytePos);
	if (index < 0 || index >= (int) chips.size())
		return -1;
	return index;
}


int PromptField::bytePosForChip(int chipIndex) const {
	if (chipIndex < 0 || chipIndex >= (int) chips.size())
		return -1;
	int seen = 0;
	for (int i = 0; i < (int) text.size();) {
		if (isChipMarkAt(text, i)) {
			if (seen == chipIndex)
				return i;
			seen++;
			i += CHIP_MARK_BYTES;
			continue;
		}
		i = string::UTF8NextCodepoint(text, i);
	}
	return -1;
}


bool PromptField::hasChip(int64_t moduleId) const {
	for (const PromptChip& chip : chips) {
		if (chip.moduleId == moduleId)
			return true;
	}
	return false;
}


void PromptField::insertChip(int64_t moduleId, const std::string& label) {
	if (moduleId < 0 || hasChip(moduleId))
		return;
	pushUndo();
	clampIndices();
	if (cursor != selection)
		insertText("");
	clampIndices();

	int chipIndex = chipCountBefore(cursor);
	PromptChip chip;
	chip.moduleId = moduleId;
	chip.label = label.empty() ? string::f("module %lld", (long long) moduleId) : label;
	if (chipIndex > (int) chips.size())
		chipIndex = (int) chips.size();
	chips.insert(chips.begin() + chipIndex, chip);

	std::string mark = CHIP_MARK;
	if (cursor < (int) text.size())
		text.insert(cursor, mark);
	else
		text += mark;
	cursor += CHIP_MARK_BYTES;
	selection = cursor;
	ChangeEvent eChange;
	onChange(eChange);
}


void PromptField::clearChips(bool notify) {
	std::vector<int64_t> removed;
	for (const PromptChip& chip : chips)
		removed.push_back(chip.moduleId);
	chips.clear();
	std::string cleaned;
	for (int i = 0; i < (int) text.size();) {
		if (isChipMarkAt(text, i)) {
			i += CHIP_MARK_BYTES;
			continue;
		}
		cleaned.push_back(text[i]);
		i++;
	}
	text.swap(cleaned);
	cursor = selection = (int) text.size();
	if (notify && onChipRemoved) {
		for (int64_t id : removed)
			onChipRemoved(id);
	}
}


void PromptField::removeChipBytes(int bytePos, bool notify) {
	int index = chipIndexAt(bytePos);
	if (index < 0)
		return;
	PromptChip removed = chips[index];
	chips.erase(chips.begin() + index);
	text.erase(bytePos, CHIP_MARK_BYTES);
	if (cursor > bytePos)
		cursor -= CHIP_MARK_BYTES;
	if (selection > bytePos)
		selection -= CHIP_MARK_BYTES;
	clampIndices();
	if (notify && onChipRemoved)
		onChipRemoved(removed.moduleId);
}


void PromptField::removeChipAt(int index, bool notify) {
	int bytePos = bytePosForChip(index);
	if (bytePos < 0) {
		if (index >= 0 && index < (int) chips.size()) {
			PromptChip removed = chips[index];
			chips.erase(chips.begin() + index);
			if (notify && onChipRemoved)
				onChipRemoved(removed.moduleId);
		}
		return;
	}
	removeChipBytes(bytePos, notify);
}


void PromptField::removeChipByModuleId(int64_t moduleId, bool notify) {
	for (int i = 0; i < (int) chips.size(); i++) {
		if (chips[i].moduleId != moduleId)
			continue;
		removeChipAt(i, notify);
		return;
	}
}


std::string PromptField::requestText() const {
	// Expand chips to labels so the model reads the inline references.
	std::string out;
	int chipIndex = 0;
	for (int i = 0; i < (int) text.size();) {
		if (isChipMarkAt(text, i)) {
			if (chipIndex < (int) chips.size()) {
				out += chips[chipIndex].label;
				chipIndex++;
			}
			i += CHIP_MARK_BYTES;
			continue;
		}
		out.push_back(text[i]);
		i++;
	}
	return string::trim(out);
}


std::string PromptField::displayText() const {
	return requestText();
}


std::vector<int64_t> PromptField::chipModuleIds() const {
	std::vector<int64_t> ids;
	for (const PromptChip& chip : chips)
		ids.push_back(chip.moduleId);
	return ids;
}


int PromptField::prevWordPos(int pos) const {
	int i = math::clamp(pos, 0, (int) text.size());
	if (i >= CHIP_MARK_BYTES && isChipMarkAt(text, i - CHIP_MARK_BYTES))
		return i - CHIP_MARK_BYTES;
	while (i > 0) {
		int prev = string::UTF8PrevCodepoint(text, i);
		if (isChipMarkAt(text, prev))
			return prev;
		if (isWordByte((unsigned char) text[prev]))
			break;
		i = prev;
	}
	while (i > 0) {
		int prev = string::UTF8PrevCodepoint(text, i);
		if (isChipMarkAt(text, prev) || !isWordByte((unsigned char) text[prev]))
			break;
		i = prev;
	}
	return i;
}


int PromptField::nextWordPos(int pos) const {
	int len = (int) text.size();
	int i = math::clamp(pos, 0, len);
	if (isChipMarkAt(text, i))
		return i + CHIP_MARK_BYTES;
	while (i < len && !isChipMarkAt(text, i) && !isWordByte((unsigned char) text[i]))
		i = string::UTF8NextCodepoint(text, i);
	if (isChipMarkAt(text, i))
		return i + CHIP_MARK_BYTES;
	while (i < len && !isChipMarkAt(text, i) && isWordByte((unsigned char) text[i]))
		i = string::UTF8NextCodepoint(text, i);
	return i;
}


void PromptField::selectWordAt(int pos) {
	int len = (int) text.size();
	if (len == 0) {
		cursor = selection = 0;
		return;
	}
	int p = math::clamp(pos, 0, len);
	if (p == len && p > 0)
		p = string::UTF8PrevCodepoint(text, p);
	if (isChipMarkAt(text, p)) {
		selection = p;
		cursor = p + CHIP_MARK_BYTES;
		return;
	}
	if (p >= CHIP_MARK_BYTES && isChipMarkAt(text, p - CHIP_MARK_BYTES)) {
		selection = p - CHIP_MARK_BYTES;
		cursor = p;
		return;
	}
	bool word = isWordByte((unsigned char) text[p]);
	int start = p;
	while (start > 0) {
		int prev = string::UTF8PrevCodepoint(text, start);
		if (isChipMarkAt(text, prev) || isWordByte((unsigned char) text[prev]) != word)
			break;
		start = prev;
	}
	int end = string::UTF8NextCodepoint(text, p);
	while (end < len && !isChipMarkAt(text, end) && isWordByte((unsigned char) text[end]) == word)
		end = string::UTF8NextCodepoint(text, end);
	selection = start;
	cursor = end;
}


void PromptField::pushUndo() {
	clampIndices();
	if (!undoStack.empty() && undoStack.back().text == text && undoStack.back().chips.size() == chips.size())
		return;
	UndoSnapshot snap;
	snap.text = text;
	snap.chips = chips;
	snap.cursor = cursor;
	snap.selection = selection;
	undoStack.push_back(snap);
	if (undoStack.size() > 100)
		undoStack.erase(undoStack.begin());
	redoStack.clear();
}


void PromptField::performUndo() {
	if (undoStack.empty())
		return;
	UndoSnapshot cur;
	cur.text = text;
	cur.chips = chips;
	cur.cursor = cursor;
	cur.selection = selection;
	redoStack.push_back(cur);
	UndoSnapshot prev = undoStack.back();
	undoStack.pop_back();
	text = prev.text;
	chips = prev.chips;
	cursor = prev.cursor;
	selection = prev.selection;
	clampIndices();
	ChangeEvent eChange;
	onChange(eChange);
}


void PromptField::performRedo() {
	if (redoStack.empty())
		return;
	UndoSnapshot cur;
	cur.text = text;
	cur.chips = chips;
	cur.cursor = cursor;
	cur.selection = selection;
	undoStack.push_back(cur);
	UndoSnapshot next = redoStack.back();
	redoStack.pop_back();
	text = next.text;
	chips = next.chips;
	cursor = next.cursor;
	selection = next.selection;
	clampIndices();
	ChangeEvent eChange;
	onChange(eChange);
}


void PromptField::setExternalText(const std::string& value, bool clearHistory) {
	suppressEditCallback = true;
	chips.clear();
	text = value;
	cursor = selection = (int) text.size();
	scrollY = 0.f;
	if (clearHistory) {
		undoStack.clear();
		redoStack.clear();
	}
	suppressEditCallback = false;
}


void PromptField::copyFrom(const PromptField& other) {
	suppressEditCallback = true;
	text = other.text;
	chips = other.chips;
	cursor = other.cursor;
	selection = other.selection;
	scrollY = other.scrollY;
	undoStack.clear();
	redoStack.clear();
	suppressEditCallback = false;
}


void PromptField::pasteSingleLine() {
	const char* raw = glfwGetClipboardString(APP->window->win);
	if (!raw)
		return;
	std::string clean;
	for (const char* p = raw; *p; p++) {
		if (*p == '\r')
			continue;
		if ((unsigned char) *p == 0xEF && p[1] == (char) 0xBF && p[2] == (char) 0xBC) {
			p += 2;
			continue;
		}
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


float PromptField::chipWidth(NVGcontext* vg, const PromptChip& chip) const {
	float labelW = notesTextWidth(vg, chip.label.c_str());
	return std::max(28.f, labelW + 16.f);
}


void PromptField::rebuildLayout(NVGcontext* vg, float width) {
	layoutSpans.clear();
	layoutWidth = width;
	float maxW = std::max(20.f, width - PAD_X * 2.f);
	float x = 0.f;
	float y = PAD_Y;
	float lineH = LINE_H;

	auto newLine = [&]() {
		x = 0.f;
		y += lineH;
	};

	if (text.empty()) {
		contentHeight = lineH + PAD_Y * 2.f;
		return;
	}

	int chipIndex = 0;
	int i = 0;
	while (i < (int) text.size()) {
		if (isChipMarkAt(text, i)) {
			PromptChip chip;
			if (chipIndex < (int) chips.size())
				chip = chips[chipIndex];
			else
				chip.label = "module";
			float w = chipWidth(vg, chip);
			if (x > 0.f && x + w > maxW)
				newLine();
			LayoutSpan span;
			span.byteStart = i;
			span.byteEnd = i + CHIP_MARK_BYTES;
			span.chipIndex = chipIndex;
			span.x = PAD_X + x;
			span.y = y;
			span.w = w;
			span.h = CHIP_H;
			layoutSpans.push_back(span);
			x += w + CHIP_GAP;
			chipIndex++;
			i += CHIP_MARK_BYTES;
			continue;
		}

		// Soft-wrap plain text by glyph.
		int next = string::UTF8NextCodepoint(text, i);
		float gw = nvgTextBounds(vg, 0.f, 0.f, text.c_str() + i, text.c_str() + next, NULL);
		if (x > 0.f && x + gw > maxW)
			newLine();

		// Merge adjacent text glyphs on the same line into one span when possible.
		if (!layoutSpans.empty() && layoutSpans.back().chipIndex < 0
			&& std::fabs(layoutSpans.back().y - y) < 0.5f
			&& layoutSpans.back().byteEnd == i) {
			layoutSpans.back().byteEnd = next;
			layoutSpans.back().w += gw;
		}
		else {
			LayoutSpan span;
			span.byteStart = i;
			span.byteEnd = next;
			span.chipIndex = -1;
			span.x = PAD_X + x;
			span.y = y;
			span.w = gw;
			span.h = lineH;
			layoutSpans.push_back(span);
		}
		x += gw;
		i = next;
	}

	contentHeight = y + lineH + PAD_Y;
}


float PromptField::preferredHeight(float width) const {
	if (!APP->window || !APP->window->vg)
		return LINE_H + PAD_Y * 2.f;
	NVGcontext* vg = APP->window->vg;
	nvgSave(vg);
	if (!prepareNotes(vg)) {
		nvgRestore(vg);
		return LINE_H + PAD_Y * 2.f;
	}
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	// Const cast for layout cache update in preferredHeight callers via non-const PromptField.
	PromptField* self = const_cast<PromptField*>(this);
	self->rebuildLayout(vg, width);
	nvgRestore(vg);
	float h = self->contentHeight;
	if (h < LINE_H + PAD_Y * 2.f)
		h = LINE_H + PAD_Y * 2.f;
	if (h > MAX_PROMPT_H)
		h = MAX_PROMPT_H;
	return h;
}


math::Vec PromptField::caretPos(NVGcontext* vg, int index) const {
	index = math::clamp(index, 0, (int) text.size());
	if (layoutSpans.empty())
		return math::Vec(PAD_X, PAD_Y + LINE_H * 0.5f);

	for (const LayoutSpan& span : layoutSpans) {
		if (index < span.byteStart)
			continue;
		if (index > span.byteEnd)
			continue;
		if (span.chipIndex >= 0) {
			if (index <= span.byteStart)
				return math::Vec(span.x, span.y + span.h * 0.5f);
			return math::Vec(span.x + span.w, span.y + span.h * 0.5f);
		}
		float x = span.x;
		int i = span.byteStart;
		while (i < span.byteEnd && i < index) {
			int next = string::UTF8NextCodepoint(text, i);
			if (next > span.byteEnd)
				next = span.byteEnd;
			x += nvgTextBounds(vg, 0.f, 0.f, text.c_str() + i, text.c_str() + next, NULL);
			i = next;
		}
		return math::Vec(x, span.y + LINE_H * 0.5f);
	}

	const LayoutSpan& last = layoutSpans.back();
	return math::Vec(last.x + last.w, last.y + last.h * 0.5f);
}


void PromptField::ensureCaretVisible() {
	clampIndices();
	float viewH = std::max(LINE_H, box.size.y);
	float maxScroll = std::max(0.f, contentHeight - viewH);
	float caretY = PAD_Y;
	if (!layoutSpans.empty()) {
		// Approximate using last layout; caller rebuilds before this.
		for (const LayoutSpan& span : layoutSpans) {
			if (cursor >= span.byteStart && cursor <= span.byteEnd) {
				caretY = span.y;
				break;
			}
			caretY = span.y;
		}
	}
	if (caretY - scrollY < PAD_Y)
		scrollY = std::max(0.f, caretY - PAD_Y);
	else if (caretY + LINE_H - scrollY > viewH - PAD_Y)
		scrollY = caretY + LINE_H - (viewH - PAD_Y);
	scrollY = math::clamp(scrollY, 0.f, maxScroll);
}


void PromptField::onSelect(const SelectEvent& e) {
	showCaret();
	TextField::onSelect(e);
}


void PromptField::onDeselect(const DeselectEvent& e) {
	draggingSelect = false;
	TextField::onDeselect(e);
}


void PromptField::onAction(const ActionEvent& e) {
	if (onSubmit)
		onSubmit();
}


void PromptField::onChange(const ChangeEvent& e) {
	clampIndices();
	showCaret();
	if (!suppressEditCallback && onEdit)
		onEdit(requestText());
}


void PromptField::onButton(const ButtonEvent& e) {
	if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
		clampIndices();
		double now = system::getTime();
		if (now - lastDoubleClickTime <= 0.35) {
			selectAll();
			lastDoubleClickTime = -10.0;
		}
		else {
			int pos = getTextPosition(e.pos);
			if (isChipMarkAt(text, pos)) {
				selection = pos;
				cursor = pos + CHIP_MARK_BYTES;
			}
			else if (e.mods & GLFW_MOD_SHIFT)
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


void PromptField::onDoubleClick(const DoubleClickEvent& e) {
	clampIndices();
	selectWordAt(cursor);
	lastDoubleClickTime = system::getTime();
	showCaret();
}


void PromptField::onDragStart(const DragStartEvent& e) {
	if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
		draggingSelect = true;
		showCaret();
	}
}


void PromptField::onDragMove(const DragMoveEvent& e) {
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
			rebuildLayout(vg, box.size.x);
			ensureCaretVisible();
		}
		nvgRestore(vg);
	}
	showCaret();
}


void PromptField::onDragEnd(const DragEndEvent& e) {
	draggingSelect = false;
}


void PromptField::onDragHover(const DragHoverEvent& e) {
	OpaqueWidget::onDragHover(e);
}


void PromptField::onSelectText(const SelectTextEvent& e) {
	if (e.codepoint < 32 || e.codepoint == 127 || e.codepoint == 0xFFFC) {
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


void PromptField::onSelectKey(const SelectKeyEvent& e) {
#if defined ARCH_MAC
	const int WORD_MOD = RACK_MOD_ALT;
#else
	const int WORD_MOD = RACK_MOD_CTRL;
#endif
	if (e.isKeyCommand(GLFW_KEY_Q, RACK_MOD_CTRL))
		return;

	clampIndices();

	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		bool handled = false;
		int mods = e.mods & RACK_MOD_MASK;

		if (e.key == GLFW_KEY_BACKSPACE) {
			pushUndo();
			if (cursor != selection) {
				int begin = std::min(cursor, selection);
				int end = std::max(cursor, selection);
				for (int i = end - CHIP_MARK_BYTES; i >= begin; i--) {
					if (isChipMarkAt(text, i))
						removeChipBytes(i, true);
				}
				cursor = selection = begin;
				insertText("");
			}
#if defined ARCH_MAC
			else if (mods == RACK_MOD_CTRL) {
				clearChips(true);
				cursor = 0;
				selection = (int) text.size();
				insertText("");
			}
#endif
			else if (mods == WORD_MOD) {
				int next = prevWordPos(cursor);
				for (int i = cursor - CHIP_MARK_BYTES; i >= next; i--) {
					if (isChipMarkAt(text, i))
						removeChipBytes(i, true);
				}
				cursor = next;
				insertText("");
			}
			else if (cursor >= CHIP_MARK_BYTES && isChipMarkAt(text, cursor - CHIP_MARK_BYTES)) {
				removeChipBytes(cursor - CHIP_MARK_BYTES, true);
				ChangeEvent eChange;
				onChange(eChange);
			}
			else {
				cursor = string::UTF8PrevCodepoint(text, cursor);
				insertText("");
			}
			handled = true;
		}
		else if (e.key == GLFW_KEY_DELETE) {
			pushUndo();
			if (cursor != selection) {
				int begin = std::min(cursor, selection);
				int end = std::max(cursor, selection);
				for (int i = end - CHIP_MARK_BYTES; i >= begin; i--) {
					if (isChipMarkAt(text, i))
						removeChipBytes(i, true);
				}
				cursor = selection = begin;
				insertText("");
			}
#if defined ARCH_MAC
			else if (mods == RACK_MOD_CTRL) {
				clearChips(true);
				cursor = 0;
				selection = (int) text.size();
				insertText("");
			}
#endif
			else if (mods == WORD_MOD) {
				int next = nextWordPos(cursor);
				for (int i = next - CHIP_MARK_BYTES; i >= cursor; i--) {
					if (isChipMarkAt(text, i))
						removeChipBytes(i, true);
				}
				cursor = next;
				insertText("");
			}
			else if (isChipMarkAt(text, cursor)) {
				removeChipBytes(cursor, true);
				ChangeEvent eChange;
				onChange(eChange);
			}
			else {
				cursor = string::UTF8NextCodepoint(text, cursor);
				insertText("");
			}
			handled = true;
		}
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
					if (cursor >= CHIP_MARK_BYTES && isChipMarkAt(text, cursor - CHIP_MARK_BYTES))
						cursor -= CHIP_MARK_BYTES;
					else
						cursor = string::UTF8PrevCodepoint(text, cursor);
					if (!shift)
						selection = cursor;
				}
			}
			handled = true;
		}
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
					if (isChipMarkAt(text, cursor))
						cursor += CHIP_MARK_BYTES;
					else
						cursor = string::UTF8NextCodepoint(text, cursor);
					if (!shift)
						selection = cursor;
				}
			}
			handled = true;
		}
		else if (e.key == GLFW_KEY_HOME || e.key == GLFW_KEY_UP) {
			bool shift = (mods & GLFW_MOD_SHIFT) != 0;
			cursor = 0;
			if (!shift)
				selection = cursor;
			handled = true;
		}
		else if (e.key == GLFW_KEY_END || e.key == GLFW_KEY_DOWN) {
			bool shift = (mods & GLFW_MOD_SHIFT) != 0;
			cursor = (int) text.size();
			if (!shift)
				selection = cursor;
			handled = true;
		}
		else if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
			selectAll();
			handled = true;
		}
		else if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
			copyClipboard();
			handled = true;
		}
		else if (e.isKeyCommand(GLFW_KEY_X, RACK_MOD_CTRL)) {
			if (cursor != selection) {
				pushUndo();
				int begin = std::min(cursor, selection);
				int end = std::max(cursor, selection);
				for (int i = end - CHIP_MARK_BYTES; i >= begin; i--) {
					if (isChipMarkAt(text, i))
						removeChipBytes(i, true);
				}
				cutClipboard();
			}
			handled = true;
		}
		else if (e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL)) {
			pasteSingleLine();
			handled = true;
		}
		else if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
			performUndo();
			handled = true;
		}
		else if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)
#if !defined ARCH_MAC
			|| e.isKeyCommand(GLFW_KEY_Y, RACK_MOD_CTRL)
#endif
		) {
			performRedo();
			handled = true;
		}
		else if (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER) {
			if (mods == 0) {
				ActionEvent eAction;
				onAction(eAction);
			}
			handled = true;
		}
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

	e.consume(this);
}


void PromptField::draw(const DrawArgs& args) {
	if (!prepareNotes(args.vg))
		return;
	clampIndices();
	nvgSave(args.vg);
	nvgScissor(args.vg, 0.f, 0.f, box.size.x, box.size.y);
	nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	bool focused = APP->event && this == APP->event->selectedWidget;
	rebuildLayout(args.vg, box.size.x);
	ensureCaretVisible();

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

	if (text.empty()) {
		if (!placeholder.empty()) {
			nvgFillColor(args.vg, TEXT_MUTED);
			nvgText(args.vg, PAD_X, PAD_Y + LINE_H * 0.5f - scrollY, placeholder.c_str(), NULL);
		}
	}
	else {
		NVGcolor chipFill = nvgRGB(0x26, 0x4f, 0x78);
		NVGcolor chipLabel = nvgRGB(0x9c, 0xdc, 0xfe);
		int selBegin = std::min(cursor, selection);
		int selEnd = std::max(cursor, selection);

		for (const LayoutSpan& span : layoutSpans) {
			float y = span.y - scrollY;
			if (y + span.h < 0.f || y > box.size.y)
				continue;

			if (focused && selBegin != selEnd && span.chipIndex < 0) {
				int a = std::max(selBegin, span.byteStart);
				int b = std::min(selEnd, span.byteEnd);
				if (b > a) {
					float x0 = span.x;
					int i = span.byteStart;
					while (i < a) {
						int next = string::UTF8NextCodepoint(text, i);
						x0 += nvgTextBounds(args.vg, 0.f, 0.f, text.c_str() + i, text.c_str() + next, NULL);
						i = next;
					}
					float x1 = x0;
					while (i < b) {
						int next = string::UTF8NextCodepoint(text, i);
						x1 += nvgTextBounds(args.vg, 0.f, 0.f, text.c_str() + i, text.c_str() + next, NULL);
						i = next;
					}
					nvgBeginPath(args.vg);
					nvgRect(args.vg, x0, y + 2.f, std::max(1.f, x1 - x0), LINE_H - 4.f);
					NVGcolor fill = TEXT_TITLE;
					fill.a = 0.24f;
					nvgFillColor(args.vg, fill);
					nvgFill(args.vg);
				}
			}

			if (span.chipIndex >= 0) {
				PromptChip chip;
				if (span.chipIndex < (int) chips.size())
					chip = chips[span.chipIndex];
				else
					chip.label = "module";
				bool selected = focused && selBegin <= span.byteStart && selEnd >= span.byteEnd && selBegin != selEnd;
				nvgBeginPath(args.vg);
				nvgRoundedRect(args.vg, span.x, y + (LINE_H - CHIP_H) * 0.5f, span.w, CHIP_H, CHIP_H * 0.5f);
				nvgFillColor(args.vg, selected ? nvgRGB(0x3a, 0x6f, 0x9e) : chipFill);
				nvgFill(args.vg);
				nvgFillColor(args.vg, chipLabel);
				nvgText(args.vg, span.x + 8.f, y + LINE_H * 0.5f, chip.label.c_str(), NULL);
			}
			else {
				nvgFillColor(args.vg, TEXT_TITLE);
				nvgText(args.vg, span.x, y + LINE_H * 0.5f, text.c_str() + span.byteStart, text.c_str() + span.byteEnd);
			}
		}
	}

	if (focused && caretVisible()) {
		math::Vec c = text.empty() ? math::Vec(PAD_X, PAD_Y + LINE_H * 0.5f) : caretPos(args.vg, cursor);
		float caretX = math::clamp(c.x, 1.f, std::max(1.f, box.size.x - 1.f));
		float caretY = c.y - scrollY;
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, caretX, caretY - LINE_H * 0.4f);
		nvgLineTo(args.vg, caretX, caretY + LINE_H * 0.4f);
		nvgStrokeColor(args.vg, TEXT_TITLE);
		nvgStrokeWidth(args.vg, 1.25f);
		nvgStroke(args.vg);
	}
	nvgRestore(args.vg);
}


int PromptField::getTextPosition(Vec mousePos) {
	if (!APP->window || !APP->window->vg)
		return 0;
	NVGcontext* vg = APP->window->vg;
	nvgSave(vg);
	if (!prepareNotes(vg)) {
		nvgRestore(vg);
		return 0;
	}
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	rebuildLayout(vg, box.size.x);
	float localY = mousePos.y + scrollY;
	float localX = mousePos.x;

	if (layoutSpans.empty()) {
		nvgRestore(vg);
		return 0;
	}

	const LayoutSpan* row = &layoutSpans.back();
	for (const LayoutSpan& span : layoutSpans) {
		if (localY >= span.y && localY <= span.y + LINE_H)
			row = &span;
	}
	float rowY = row->y;
	int best = (int) text.size();
	float bestDist = 1e9f;
	for (const LayoutSpan& span : layoutSpans) {
		if (std::fabs(span.y - rowY) > 0.5f)
			continue;
		if (span.chipIndex >= 0) {
			float mid = span.x + span.w * 0.5f;
			if (localX < mid) {
				float d = std::fabs(localX - span.x);
				if (d < bestDist) {
					bestDist = d;
					best = span.byteStart;
				}
			}
			else {
				float d = std::fabs(localX - (span.x + span.w));
				if (d < bestDist) {
					bestDist = d;
					best = span.byteEnd;
				}
			}
			continue;
		}
		float x = span.x;
		int i = span.byteStart;
		while (i < span.byteEnd) {
			int next = string::UTF8NextCodepoint(text, i);
			float gw = nvgTextBounds(vg, 0.f, 0.f, text.c_str() + i, text.c_str() + next, NULL);
			float mid = x + gw * 0.5f;
			float d0 = std::fabs(localX - x);
			float d1 = std::fabs(localX - (x + gw));
			if (localX < mid && d0 < bestDist) {
				bestDist = d0;
				best = i;
			}
			else if (localX >= mid && d1 < bestDist) {
				bestDist = d1;
				best = next;
			}
			x += gw;
			i = next;
		}
	}
	nvgRestore(vg);
	return best;
}


} // namespace studio_engineer
