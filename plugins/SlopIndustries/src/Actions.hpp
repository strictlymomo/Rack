#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <rack.hpp>

#include "StudioEngineerTypes.hpp"


namespace studio_engineer {

struct PermuteRunState {
	rack::history::ComplexAction* complex = NULL;
	std::vector<int64_t> contextIds;
	std::vector<int64_t> addedIds;
	std::map<std::string, int64_t> aliases;
	std::string combinedSummary;
	std::string lastSameReason;
	int totalApplied = 0;
	int totalFailures = 0;
	int roundsCompleted = 0;
	bool expectResearch = false;
	bool researchShown = false;
	int64_t selfModuleId = -1;
	PermuteStopReason stopReason = PERMUTE_STOP_NONE;
	bool lastModelDone = true;
	bool lastWantedContinue = false;
	ContinueReason lastContinueReason = CONTINUE_NONE;

	void reset() {
		if (complex) {
			delete complex;
			complex = NULL;
		}
		contextIds.clear();
		addedIds.clear();
		aliases.clear();
		combinedSummary.clear();
		lastSameReason.clear();
		totalApplied = 0;
		totalFailures = 0;
		roundsCompleted = 0;
		expectResearch = false;
		researchShown = false;
		stopReason = PERMUTE_STOP_NONE;
		lastModelDone = true;
		lastWantedContinue = false;
		lastContinueReason = CONTINUE_NONE;
	}
};


struct ActionOutcome {
	bool ok = false;
	bool applied = false;
	std::string title;
	std::string detail;
	std::string fullDetail;
	std::string diag;
	std::string addedDetail;
};


struct RoundResult {
	int roundNumber = 1;
	bool parseError = false;
	bool modelDone = true;
	bool hasUnwiredAddedModules = false;
	bool shouldContinue = false;
	/** True when the round wants another pass even if a budget blocked it. */
	bool wantedContinue = false;
	ContinueReason continueReason = CONTINUE_NONE;
	PermuteStopReason stopReason = PERMUTE_STOP_NONE;
	int appliedCount = 0;
	int failedCount = 0;
	std::string research;
	std::string explanation;
	std::string feedbackForModel;
	std::vector<ChainStep> steps;
};


RoundResult executePermuteRound(const std::string& modelText, int roundNumber, PermuteRunState& run);

} // namespace studio_engineer
