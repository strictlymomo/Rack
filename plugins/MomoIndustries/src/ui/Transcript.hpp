#pragma once

#include <functional>
#include <vector>

#include <rack.hpp>

#include "../StudioEngineerTypes.hpp"


namespace studio_engineer {

struct ChainHit {
	int line = -1;
	int step = -1;
	rack::math::Rect box;
};


struct Transcript : rack::widget::Widget {
	struct CachedStepLayout {
		float y = 0.f;
		float stepH = 16.f;
		float detailY = 0.f;
	};

	struct CachedLineLayout {
		bool chain = false;
		float y = 0.f;
		float textW = 20.f;
		float bodyW = 20.f;
		float ruleTop = 0.f;
		float ruleBottom = 0.f;
		std::vector<CachedStepLayout> steps;
	};

	std::vector<ChatLine>* lines = NULL;
	int* revision = NULL;
	int* layoutRevision = NULL;
	int seenRevision = -1;
	bool forcePin = false;
	std::function<void(int, int)> onToggle;
	std::vector<ChainHit> hits;

	bool layoutValid = false;
	const std::vector<ChatLine>* cachedLinesPtr = NULL;
	int cachedRevision = -1;
	int cachedLayoutRevision = -1;
	float cachedWidth = -1.f;
	float cachedContentH = 28.f;
	std::vector<CachedLineLayout> cachedLines;

	bool isLayoutDirty(float width) const;
	void rebuildLayout(NVGcontext* vg, float width);
	void step() override;
	void draw(const DrawArgs& args) override;
	void onButton(const ButtonEvent& e) override;
};


struct Conversation : rack::ui::ScrollWidget {
	Transcript* transcript = NULL;

	Conversation();
	void step() override;
};

} // namespace studio_engineer
