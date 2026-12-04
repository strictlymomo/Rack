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


int PromptField::prevWordPos(int pos) const {
	int i = math::clamp(pos, 0, (int) text.size());
	while (i > 0) {
		int prev = string::UTF8PrevCodepoint(text, i);
		if (isWordByte((unsigned char) text[prev]))
			break;
		i = prev;
	}
	while (i > 0) {
		int prev = string::UTF8PrevCodepoint(text, i);
		if (!isWordByte((unsigned char) text[prev]))
			break;
		i = prev;
	}
	return i;
}


int PromptField::nextWordPos(int pos) const {
	int len = (int) text.size();
	int i = math::clamp(pos, 0, len);
	while (i < len && !isWordByte((unsigned char) text[i]))
		i = string::UTF8NextCodepoint(text, i);
	while (i < len && isWordByte((unsigned char) text[i]))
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
	bool word = isWordByte((unsigned char) text[p]);
	int start = p;
	while (start > 0) {
		int prev = string::UTF8PrevCodepoint(text, start);
		if (isWordByte((unsigned char) text[prev]) != word)
			break;
		start = prev;
	}
	int end = string::UTF8NextCodepoint(text, p);
	while (end < len && isWordByte((unsigned char) text[end]) == word)
		end = string::UTF8NextCodepoint(text, end);
	selection = start;
	cursor = end;
}


void PromptField::pushUndo() {
	clampIndices();
	if (!undoStack.empty() && undoStack.back().text == text)
		return;
	UndoSnapshot snap;
	snap.text = text;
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
	cur.cursor = cursor;
	cur.selection = selection;
	redoStack.push_back(cur);
	UndoSnapshot prev = undoStack.back();
	undoStack.pop_back();
	text = prev.text;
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
	cur.cursor = cursor;
	cur.selection = selection;
	undoStack.push_back(cur);
	UndoSnapshot next = redoStack.back();
	redoStack.pop_back();
	text = next.text;
	cursor = next.cursor;
	selection = next.selection;
	clampIndices();
	ChangeEvent eChange;
	onChange(eChange);
}


void PromptField::setExternalText(const std::string& value, bool clearHistory) {
	suppressEditCallback = true;
	text = value;
	cursor = selection = (int) text.size();
	scrollX = 0.f;
	if (clearHistory) {
		undoStack.clear();
		redoStack.clear();
	}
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


float PromptField::textAdvanceAt(NVGcontext* vg, int index) const {
	if (index <= 0 || text.empty())
		return 0.f;
	index = std::min(index, (int) text.size());
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), text.c_str() + index, NULL);
}


void PromptField::ensureCaretVisible(NVGcontext* vg) {
	clampIndices();
	float viewW = std::max(8.f, box.size.x - PAD_X * 2.f);
	float totalW = textAdvanceAt(vg, (int) text.size());
	if (totalW <= viewW) {
		scrollX = 0.f;
		return;
	}
	float caretX = textAdvanceAt(vg, cursor);
	if (caretX - scrollX < 0.f)
		scrollX = std::max(0.f, caretX - 12.f);
	else if (caretX - scrollX > viewW - 2.f)
		scrollX = caretX - (viewW - 2.f);
	float maxScroll = std::max(0.f, totalW - viewW + 4.f);
	scrollX = math::clamp(scrollX, 0.f, maxScroll);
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
		onEdit(text);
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
			if (e.mods & GLFW_MOD_SHIFT)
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
			ensureCaretVisible(vg);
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
	if (e.codepoint < 32 || e.codepoint == 127) {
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
	// Allow Cmd+Q / Ctrl+Q to quit Rack cleanly.
	if (e.isKeyCommand(GLFW_KEY_Q, RACK_MOD_CTRL))
		return;

	clampIndices();

	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		bool handled = false;
		int mods = e.mods & RACK_MOD_MASK;

		// Backspace variants
		if (e.key == GLFW_KEY_BACKSPACE) {
			pushUndo();
			if (cursor != selection) {
				insertText("");
			}
#if defined ARCH_MAC
			else if (mods == RACK_MOD_CTRL) {
				cursor = 0;
				insertText("");
			}
#endif
			else if (mods == WORD_MOD) {
				cursor = prevWordPos(cursor);
				insertText("");
			}
			else {
				cursor = string::UTF8PrevCodepoint(text, cursor);
				insertText("");
			}
			handled = true;
		}
		// Delete variants
		else if (e.key == GLFW_KEY_DELETE) {
			pushUndo();
			if (cursor != selection) {
				insertText("");
			}
#if defined ARCH_MAC
			else if (mods == RACK_MOD_CTRL) {
				cursor = (int) text.size();
				insertText("");
			}
#endif
			else if (mods == WORD_MOD) {
				cursor = nextWordPos(cursor);
				insertText("");
			}
			else {
				cursor = string::UTF8NextCodepoint(text, cursor);
				insertText("");
			}
			handled = true;
		}
		// Left arrow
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
					cursor = string::UTF8PrevCodepoint(text, cursor);
					if (!shift)
						selection = cursor;
				}
			}
			handled = true;
		}
		// Right arrow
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
					cursor = string::UTF8NextCodepoint(text, cursor);
					if (!shift)
						selection = cursor;
				}
			}
			handled = true;
		}
		// Home / Up -> start of line
		else if (e.key == GLFW_KEY_HOME || e.key == GLFW_KEY_UP) {
			bool shift = (mods & GLFW_MOD_SHIFT) != 0;
			cursor = 0;
			if (!shift)
				selection = cursor;
			handled = true;
		}
		// End / Down -> end of line
		else if (e.key == GLFW_KEY_END || e.key == GLFW_KEY_DOWN) {
			bool shift = (mods & GLFW_MOD_SHIFT) != 0;
			cursor = (int) text.size();
			if (!shift)
				selection = cursor;
			handled = true;
		}
		// Cmd/Ctrl+A: Select all
		else if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
			selectAll();
			handled = true;
		}
		// Cmd/Ctrl+C: Copy
		else if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
			copyClipboard();
			handled = true;
		}
		// Cmd/Ctrl+X: Cut
		else if (e.isKeyCommand(GLFW_KEY_X, RACK_MOD_CTRL)) {
			if (cursor != selection) {
				pushUndo();
				cutClipboard();
			}
			handled = true;
		}
		// Cmd/Ctrl+V: Paste (single-line normalized)
		else if (e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL)) {
			pasteSingleLine();
			handled = true;
		}
		// Cmd/Ctrl+Z: Undo text
		else if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
			performUndo();
			handled = true;
		}
		// Cmd/Ctrl+Shift+Z or Ctrl+Y: Redo text
		else if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)
#if !defined ARCH_MAC
			|| e.isKeyCommand(GLFW_KEY_Y, RACK_MOD_CTRL)
#endif
		) {
			performRedo();
			handled = true;
		}
		// Enter / Keypad Enter
		else if (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER) {
			if (mods == 0) {
				ActionEvent eAction;
				onAction(eAction);
			}
			// Shift+Enter is intentionally ignored in single-line prompt and consumed.
			handled = true;
		}
		// Escape: unfocus cleanly without leaking to Rack fullscreen toggle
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

	// Consume ALL keys (press, repeat, release, held) while focused so Rack global hotkeys
	// and MIDI keyboard notes never leak through while typing.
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
	ensureCaretVisible(args.vg);

	float originX = PAD_X - scrollX;
	float midY = box.size.y * 0.5f;

	// Subtle focus top accent when active.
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

	// Draw selection highlight behind text.
	if (focused && !text.empty()) {
		int begin = std::min(cursor, selection);
		int end = std::max(cursor, selection);
		if (begin != end) {
			float x0 = originX + textAdvanceAt(args.vg, begin);
			float x1 = originX + textAdvanceAt(args.vg, end);
			nvgBeginPath(args.vg);
			nvgRect(args.vg, x0, 4.f, std::max(1.f, x1 - x0), box.size.y - 8.f);
			NVGcolor fill = TEXT_TITLE;
			fill.a = 0.24f;
			nvgFillColor(args.vg, fill);
			nvgFill(args.vg);
		}
	}

	// Draw text or placeholder (single pass).
	if (text.empty()) {
		if (!placeholder.empty()) {
			nvgFillColor(args.vg, TEXT_MUTED);
			nvgText(args.vg, PAD_X, midY, placeholder.c_str(), NULL);
		}
	}
	else {
		nvgFillColor(args.vg, TEXT_TITLE);
		nvgText(args.vg, originX, midY, text.c_str(), NULL);
	}

	// Draw caret.
	if (focused && caretVisible()) {
		float caretX = text.empty() ? PAD_X : (originX + textAdvanceAt(args.vg, cursor));
		caretX = math::clamp(caretX, 1.f, std::max(1.f, box.size.x - 1.f));
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, caretX, 5.f);
		nvgLineTo(args.vg, caretX, box.size.y - 5.f);
		nvgStrokeColor(args.vg, TEXT_TITLE);
		nvgStrokeWidth(args.vg, 1.25f);
		nvgStroke(args.vg);
	}
	nvgRestore(args.vg);
}


int PromptField::getTextPosition(Vec mousePos) {
	if (!APP->window || !APP->window->vg || text.empty())
		return 0;
	NVGcontext* vg = APP->window->vg;
	nvgSave(vg);
	if (!prepareNotes(vg)) {
		nvgRestore(vg);
		return 0;
	}
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	float totalW = textAdvanceAt(vg, (int) text.size());
	float target = mousePos.x - PAD_X + scrollX;
	if (target <= 0.f) {
		nvgRestore(vg);
		return 0;
	}
	if (target >= totalW) {
		nvgRestore(vg);
		return (int) text.size();
	}

	std::vector<NVGglyphPosition> glyphs(text.size() + 1);
	int nglyphs = nvgTextGlyphPositions(vg, 0.f, 0.f, text.c_str(), text.c_str() + text.size(), glyphs.data(), (int) glyphs.size());
	int best = (int) text.size();
	for (int i = 0; i < nglyphs; i++) {
		float startX = glyphs[i].x;
		float endX = (i + 1 < nglyphs) ? glyphs[i + 1].x : totalW;
		float midX = 0.5f * (startX + endX);
		if (target < midX) {
			best = (int) (glyphs[i].str - text.c_str());
			break;
		}
	}
	nvgRestore(vg);
	return math::clamp(best, 0, (int) text.size());
}

} // namespace studio_engineer
