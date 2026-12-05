#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <rack.hpp>


namespace studio_engineer {

constexpr float ICON_HIT = 24.f;
constexpr int MAX_ACTIONS_PER_ROUND = 16;
constexpr int MAX_TOTAL_ACTIONS = 36;
constexpr int MAX_PERMUTE_ROUNDS = 5;
constexpr size_t MAX_SNAPSHOT_CHARS = 45000;
constexpr int COMPLETION_TOKEN_BUDGET = 6000;

extern const char* const DEFAULT_API_URL;
extern const char* const DEFAULT_MODEL;


enum StepState {
	STEP_WAIT = 0,
	STEP_RUN = 1,
	STEP_OK = 2,
	STEP_FAIL = 3
};


enum StepKind {
	STEP_KIND_GENERIC = 0,
	STEP_KIND_CONTEXT,
	STEP_KIND_SEND,
	STEP_KIND_RESEARCH,
	STEP_KIND_PLAN,
	STEP_KIND_ACTION,
	STEP_KIND_NEXT_ROUND,
	STEP_KIND_UNDO,
	STEP_KIND_ERROR
};


enum ContinueReason {
	CONTINUE_NONE = 0,
	CONTINUE_ERROR,
	CONTINUE_UNWIRED,
	CONTINUE_PLAN,
	CONTINUE_EMPTY
};


enum PermuteStopReason {
	PERMUTE_STOP_NONE = 0,
	PERMUTE_STOP_MODEL_DONE,
	PERMUTE_STOP_ROUND_LIMIT,
	PERMUTE_STOP_ACTION_BUDGET,
	PERMUTE_STOP_CANCELLED,
	PERMUTE_STOP_API_FAILED,
	PERMUTE_STOP_NOT_ON_RACK
};


const char* continueReasonTag(ContinueReason reason);
const char* permuteStopReasonTag(PermuteStopReason reason);
std::string formatPermuteStopSummary(PermuteStopReason reason, int roundsCompleted, int totalApplied, int totalFailures);


struct ChainStep {
	StepState state = STEP_WAIT;
	StepKind kind = STEP_KIND_GENERIC;
	int roundNumber = 0;
	std::string title;
	std::string detail;
	// Optional unclipped detail included when the user copies the transcript.
	std::string fullDetail;
	bool open = false;
};


struct ChatLine {
	bool user = false;
	std::string text;
	std::string mode;
	std::string context;
	bool chain = false;
	bool open = true;
	std::string summary;
	StepState summaryState = STEP_RUN;
	std::vector<ChainStep> steps;
	std::string finalOutput;
};


struct ChatMessage {
	std::string role;
	std::string content;
};

} // namespace studio_engineer
