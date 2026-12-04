#pragma once

#include <string>

#include <rack.hpp>

#include "../StudioEngineerTypes.hpp"


namespace studio_engineer {

// Share Tech Mono, 12 px. One size for the transcript hierarchy.
// Output tokens and bold user prompts are near white.
// Chain-of-thought summaries and step titles are mid gray. Secondary text is dimmer gray.
constexpr float NOTES_FONT_SIZE = 12.f;
constexpr float HEADER_H = 26.f;
constexpr float PROMPT_H = 26.f;

extern const NVGcolor TEXT_TITLE;
extern const NVGcolor TEXT_DETAIL;
extern const NVGcolor TEXT_MUTED;
extern const NVGcolor TEXT_FAIL;
extern const NVGcolor NOTES_BG;


bool prepareNotes(NVGcontext* vg);
NVGcolor summaryColor(StepState state);
NVGcolor stepTitleColor(StepState state);
NVGcolor stepDetailColor(const ChainStep& step);
float notesTextHeight(NVGcontext* vg, float width, const std::string& text);
float notesTextWidth(NVGcontext* vg, const char* text);
void drawStepMark(NVGcontext* vg, float x, float y, StepState state, bool open, bool summary, NVGcolor color);
void drawCornerIcon(NVGcontext* vg, rack::math::Rect box, NVGcolor color, bool closeIcon);
void drawCopyIcon(NVGcontext* vg, rack::math::Rect box, NVGcolor color, bool checked);

} // namespace studio_engineer
