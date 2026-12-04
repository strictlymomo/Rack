#pragma once

#include <functional>
#include <string>
#include <vector>

#include <rack.hpp>


namespace studio_engineer {

struct PromptField : rack::ui::TextField {
	static constexpr float PAD_X = 8.f;

	struct UndoSnapshot {
		std::string text;
		int cursor = 0;
		int selection = 0;
	};

	std::function<void()> onSubmit;
	std::function<void(const std::string&)> onEdit;
	double caretEpoch = 0.0;
	double lastDoubleClickTime = -10.0;
	float scrollX = 0.f;
	bool draggingSelect = false;
	bool suppressEditCallback = false;
	std::vector<UndoSnapshot> undoStack;
	std::vector<UndoSnapshot> redoStack;

	void showCaret();
	bool caretVisible() const;
	void clampIndices();
	static bool isWordByte(unsigned char c);
	int prevWordPos(int pos) const;
	int nextWordPos(int pos) const;
	void selectWordAt(int pos);
	void pushUndo();
	void performUndo();
	void performRedo();
	void setExternalText(const std::string& value, bool clearHistory);
	void pasteSingleLine();
	float textAdvanceAt(NVGcontext* vg, int index) const;
	void ensureCaretVisible(NVGcontext* vg);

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
