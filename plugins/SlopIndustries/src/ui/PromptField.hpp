#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <rack.hpp>


namespace studio_engineer {

struct PromptChip {
	int64_t moduleId = -1;
	std::string label;
};


/** Wrapping compose field with inline module chips (U+FFFC marks). */
struct PromptField : rack::ui::TextField {
	static constexpr float PAD_X = 8.f;
	static constexpr float PAD_Y = 5.f;
	static constexpr float LINE_H = 22.f;
	static constexpr float CHIP_H = 18.f;
	static constexpr float CHIP_GAP = 4.f;
	static constexpr float MAX_PROMPT_H = 96.f;
	/** UTF-8 for U+FFFC. One chip object occupies this codepoint in the string. */
	static constexpr const char* CHIP_MARK = "\xEF\xBF\xBC";
	static constexpr int CHIP_MARK_BYTES = 3;

	struct UndoSnapshot {
		std::string text;
		std::vector<PromptChip> chips;
		int cursor = 0;
		int selection = 0;
	};

	struct LayoutSpan {
		int byteStart = 0;
		int byteEnd = 0;
		int chipIndex = -1;
		float x = 0.f;
		float y = 0.f;
		float w = 0.f;
		float h = 0.f;
	};

	std::function<void()> onSubmit;
	std::function<void(const std::string&)> onEdit;
	std::function<void(int64_t)> onChipRemoved;
	double caretEpoch = 0.0;
	double lastDoubleClickTime = -10.0;
	float scrollY = 0.f;
	bool draggingSelect = false;
	bool suppressEditCallback = false;
	std::vector<UndoSnapshot> undoStack;
	std::vector<UndoSnapshot> redoStack;
	std::vector<PromptChip> chips;
	std::vector<LayoutSpan> layoutSpans;
	float contentHeight = LINE_H + PAD_Y * 2.f;
	float layoutWidth = -1.f;

	void showCaret();
	bool caretVisible() const;
	void clampIndices();
	static bool isWordByte(unsigned char c);
	static bool isChipMarkAt(const std::string& text, int bytePos);
	int chipIndexAt(int bytePos) const;
	int chipCountBefore(int bytePos) const;
	int bytePosForChip(int chipIndex) const;
	bool hasChip(int64_t moduleId) const;
	void insertChip(int64_t moduleId, const std::string& label);
	void clearChips(bool notify);
	void removeChipBytes(int bytePos, bool notify);
	void removeChipAt(int index, bool notify);
	void removeChipByModuleId(int64_t moduleId, bool notify);
	std::string requestText() const;
	std::string displayText() const;
	std::vector<int64_t> chipModuleIds() const;
	int prevWordPos(int pos) const;
	int nextWordPos(int pos) const;
	void selectWordAt(int pos);
	void pushUndo();
	void performUndo();
	void performRedo();
	void setExternalText(const std::string& value, bool clearHistory);
	void copyFrom(const PromptField& other);
	void pasteSingleLine();
	float chipWidth(NVGcontext* vg, const PromptChip& chip) const;
	void rebuildLayout(NVGcontext* vg, float width);
	float preferredHeight(float width) const;
	rack::math::Vec caretPos(NVGcontext* vg, int index) const;
	void ensureCaretVisible();

	void onSelect(const SelectEvent& e) override;
	void onDeselect(const DeselectEvent& e) override;
	void onAction(const ActionEvent& e) override;
	void onChange(const ChangeEvent& e) override;
	void onButton(const ButtonEvent& e) override;
	void onDoubleClick(const DoubleClickEvent& e) override;
	void onDragStart(const DragStartEvent& e) override;
	void onDragMove(const DragMoveEvent& e) override;
	void onDragEnd(const DragEndEvent& e) override;
	void onDragHover(const DragHoverEvent& e) override;
	void onSelectText(const SelectTextEvent& e) override;
	void onSelectKey(const SelectKeyEvent& e) override;
	void draw(const DrawArgs& args) override;
	int getTextPosition(rack::math::Vec mousePos) override;
};

} // namespace studio_engineer
