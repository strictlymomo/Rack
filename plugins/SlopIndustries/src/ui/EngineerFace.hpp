#pragma once

#include <functional>
#include <string>
#include <vector>

#include <rack.hpp>

#include "../StudioEngineerTypes.hpp"
#include "Icons.hpp"
#include "PromptField.hpp"
#include "Transcript.hpp"


namespace studio_engineer {

struct SendButton : rack::widget::OpaqueWidget {
	std::function<void()> action;
	bool enabled = true;
	bool stopping = false;

	void draw(const DrawArgs& args) override;
	void onButton(const ButtonEvent& e) override;
};


struct EngineerFace : rack::widget::Widget {
	bool floating = false;
	bool live = true;
	std::vector<ChatLine>* lines = NULL;
	int* revision = NULL;
	int* layoutRevision = NULL;
	std::string* promptText = NULL;
	bool* permuteMode = NULL;
	bool* busy = NULL;
	bool* apiOk = NULL;
	double* copiedUntil = NULL;
	std::string* contextLine = NULL;
	std::function<void()> onSend;
	std::function<void()> onStop;
	std::function<void(bool)> onMode;
	std::function<void()> onCopy;
	std::function<void()> onExport;
	std::function<void()> onExpand;
	std::function<void(int, int)> onToggle;
	Conversation* conversation = NULL;
	Transcript* transcript = NULL;
	PromptField* prompt = NULL;
	SendButton* sendButton = NULL;
	rack::math::Rect askBox;
	rack::math::Rect permuteBox;
	rack::math::Rect copyBox;
	rack::math::Rect exportBox;
	rack::math::Rect expandBox;
	bool showContext = false;

	bool headerLayoutValid = false;
	float cachedHeaderWidth = -1.f;
	float cachedTitleW = 0.f;
	float promptAreaH = PROMPT_H;
	std::string cachedHeaderContext;

	EngineerFace();
	void detach();
	void layoutHeader(NVGcontext* vg);
	void step() override;
	void drawHeader(NVGcontext* vg);
	void draw(const DrawArgs& args) override;
	void onButton(const ButtonEvent& e) override;
};


struct EngineerPanel : rack::widget::OpaqueWidget {
	EngineerFace* face = NULL;

	EngineerPanel();
	void step() override;
	void draw(const DrawArgs& args) override;
	void onHoverScroll(const HoverScrollEvent& e) override;
};

} // namespace studio_engineer
