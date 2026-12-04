#pragma once

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "StudioEngineerTypes.hpp"


namespace studio_engineer {

struct ApiConfig {
	std::string url;
	std::string model;
	std::string key;
	bool valid = false;
};


struct RequestOptions {
	bool completionTokens = false;
	bool includeTemperature = true;
	bool lowReasoning = false;
};


struct ModelCallResult {
	bool ok = false;
	std::string text;
};


enum class JobEventType {
	RoundReady,
	Failed,
	Done
};


struct JobEvent {
	JobEventType type = JobEventType::Done;
	bool permute = false;
	int roundNumber = 0;
	std::string text;
};


struct Job {
	std::mutex mutex;
	std::condition_variable cv;
	bool busy = false;
	bool cancelled = false;
	std::deque<JobEvent> events;

	// UI -> worker handshake for multi-round permute execution.
	bool roundExecuted = false;
	bool continueNextRound = false;
	std::string nextUserFeedback;
};


std::string redactKey(std::string text);
std::string keyFromSettings();
bool allowsEmptyKey(const std::string& url);
ApiConfig resolveApiConfig();

RequestOptions defaultRequestOptions(const std::string& model);
std::string chatRequestBody(const std::string& model, const std::vector<ChatMessage>& messages, bool permute, const RequestOptions& options);
ModelCallResult parseHttpModelResponse(long httpStatus, const std::string& error, const std::string& response);
ModelCallResult callModelOnce(
	const std::string& url,
	const std::string& key,
	const std::string& model,
	const std::vector<ChatMessage>& messages,
	bool permute,
	RequestOptions& options);

void runAnalyzeWorker(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt);
void runPermuteWorker(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt);

} // namespace studio_engineer
