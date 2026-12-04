#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <rack.hpp>

#include "../StudioEngineerTypes.hpp"


namespace studio_engineer {

struct ChainHit {
	int line = -1;
	int step = -1;
	float markRightX = 0.f;
	rack::math::Rect box;
};


struct CopyHit {
	int line = -1;
	rack::math::Rect box;
};


struct ModuleRefHit {
	int64_t moduleId = -1;
	rack::math::Rect box;
};


struct Transcript : rack::widget::Widget {
	struct VisualRow {
		float x = 0.f;
		float y = 0.f;
		float width = 0.f;
		float height = 15.f;
		size_t textStart = 0;
		size_t textEnd = 0;
		size_t blockStart = 0;
		size_t blockEnd = 0;
		bool bold = false;
		NVGcolor color;
	};

	struct CachedRule {
		float x = 0.f;
		float top = 0.f;
		float bottom = 0.f;
	};

	struct CachedMark {
		float x = 0.f;
		float y = 0.f;
		StepState state = STEP_OK;
		bool open = false;
		bool summary = false;
		NVGcolor color;
	rack::math::Rect copyBox;
	};

	std::vector<ChatLine>* lines = NULL;
	int* revision = NULL;
	int* layoutRevision = NULL;
	int seenRevision = -1;
	bool forcePin = false;
	std::function<void(int, int)> onToggle;
	std::function<void(int)> onCopyLine;
	std::vector<ChainHit> hits;
	std::vector<CopyHit> copyHits;
	std::vector<ModuleRefHit> moduleRefHits;
	int64_t hoveredModuleId = -1;

	bool layoutValid = false;
	const std::vector<ChatLine>* cachedLinesPtr = NULL;
	int cachedRevision = -1;
	int cachedLayoutRevision = -1;
	float cachedWidth = -1.f;
	float cachedContentH = 28.f;
	std::string plainText;
	std::vector<VisualRow> visualRows;
	std::vector<CachedRule> cachedRules;
	std::vector<CachedMark> cachedMarks;

	// Text selection state (byte offsets into plainText).
	size_t selAnchor = 0;
	size_t selCursor = 0;
	bool draggingSelect = false;
	bool dragMoved = false;
	bool suppressToggleOnRelease = false;
	rack::math::Vec pressPos;
	int pressHitLine = -1;
	int pressHitStep = -1;
	double lastDoubleClickTime = -10.0;

	bool isLayoutDirty(float width) const;
	void rebuildLayout(NVGcontext* vg, float width);

	void clampSelection();
	bool hasSelection() const;
	std::string selectedText() const;
	void copySelection() const;
	void copyAllVisible() const;
	void selectAll();
	void clearSelection();
	void selectWordAt(size_t pos);
	void selectBlockAt(size_t pos);
	size_t textIndexAt(rack::math::Vec pos) const;
	void createContextMenu();
	void updateHoveredModule(rack::math::Vec pos);

	void step() override;
	void draw(const DrawArgs& args) override;
	void onButton(const ButtonEvent& e) override;
	void onHover(const HoverEvent& e) override;
	void onLeave(const LeaveEvent& e) override;
	void onDoubleClick(const DoubleClickEvent& e) override;
	void onDragMove(const DragMoveEvent& e) override;
	void onDragEnd(const DragEndEvent& e) override;
	void onSelectKey(const SelectKeyEvent& e) override;
};


struct Conversation : rack::ui::ScrollWidget {
	Transcript* transcript = NULL;

	Conversation();
	void step() override;
};

} // namespace studio_engineer
