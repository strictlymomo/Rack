#include "LlmClient.hpp"

#include <cstdlib>
#include <cstring>
#include <map>

#include <rack.hpp>


using namespace rack;

namespace studio_engineer {

const char* const DEFAULT_API_URL = "https://api.openai.com/v1/chat/completions";
const char* const DEFAULT_MODEL = "gpt-4o-mini";


std::string redactKey(std::string text) {
	std::string key = string::trim(settings::llmApiKey);
	if (key.size() < 12) {
		const char* rackKey = std::getenv("RACK_LLM_API_KEY");
		if (rackKey && std::strlen(rackKey) >= 12)
			key = rackKey;
	}
	if (key.size() < 12) {
		const char* openAiKey = std::getenv("OPENAI_API_KEY");
		if (openAiKey && std::strlen(openAiKey) >= 12)
			key = openAiKey;
	}
	if (key.size() < 12)
		return text;
	size_t pos = 0;
	while ((pos = text.find(key, pos)) != std::string::npos) {
		text.replace(pos, key.size(), "[redacted]");
		pos += 10;
	}
	return text;
}


std::string keyFromSettings() {
	std::string key = string::trim(settings::llmApiKey);
	if (!key.empty())
		return key;
	const char* rackKey = std::getenv("RACK_LLM_API_KEY");
	if (rackKey && rackKey[0])
		return rackKey;
	const char* openAiKey = std::getenv("OPENAI_API_KEY");
	if (openAiKey && openAiKey[0])
		return openAiKey;
	return "";
}


bool allowsEmptyKey(const std::string& url) {
	return url.find("127.0.0.1") != std::string::npos
		|| url.find("localhost") != std::string::npos
		|| url.find("0.0.0.0") != std::string::npos;
}


ApiConfig resolveApiConfig() {
	ApiConfig cfg;
	cfg.url = string::trim(settings::llmApiUrl);
	if (cfg.url.empty())
		cfg.url = DEFAULT_API_URL;
	cfg.model = string::trim(settings::llmModel);
	if (cfg.model.empty())
		cfg.model = DEFAULT_MODEL;
	cfg.key = keyFromSettings();
	cfg.valid = !cfg.url.empty() && !cfg.model.empty() && (allowsEmptyKey(cfg.url) || !cfg.key.empty());
	return cfg;
}


static bool reasoningType(const std::string& type) {
	std::string name = string::lowercase(type);
	return name == "reasoning" || name == "reasoning_text" || name == "thinking";
}


static std::string textField(json_t* object, const char* key) {
	if (!json_is_object(object))
		return "";
	json_t* value = json_object_get(object, key);
	if (json_is_string(value))
		return json_string_value(value);
	if (!json_is_object(value))
		return "";
	json_t* inner = json_object_get(value, "value");
	if (json_is_string(inner))
		return json_string_value(inner);
	inner = json_object_get(value, "content");
	if (json_is_string(inner))
		return json_string_value(inner);
	return "";
}


static std::string contentText(json_t* contentJ, int depth);


static std::string partText(json_t* partJ, int depth) {
	if (json_is_string(partJ))
		return json_string_value(partJ);
	if (!json_is_object(partJ) || depth > 4)
		return "";
	json_t* typeJ = json_object_get(partJ, "type");
	std::string type = json_is_string(typeJ) ? json_string_value(typeJ) : "";
	if (reasoningType(type))
		return "";
	std::string text = textField(partJ, "text");
	if (string::trim(text).empty())
		text = textField(partJ, "output_text");
	if (string::trim(text).empty())
		text = textField(partJ, "refusal");
	if (!string::trim(text).empty())
		return text;
	json_t* nested = json_object_get(partJ, "content");
	if (nested && nested != partJ)
		return contentText(nested, depth + 1);
	return "";
}


static std::string contentText(json_t* contentJ, int depth) {
	if (!contentJ || depth > 4)
		return "";
	if (json_is_string(contentJ))
		return json_string_value(contentJ);
	if (json_is_object(contentJ))
		return partText(contentJ, depth);
	if (!json_is_array(contentJ))
		return "";
	std::string text;
	size_t index;
	json_t* partJ;
	json_array_foreach(contentJ, index, partJ)
		text += partText(partJ, depth);
	return text;
}


static std::string messageVisibleText(json_t* messageJ) {
	if (json_is_string(messageJ))
		return json_string_value(messageJ);
	if (!json_is_object(messageJ))
		return "";
	std::string text = contentText(json_object_get(messageJ, "content"), 0);
	if (!string::trim(text).empty())
		return text;
	text = textField(messageJ, "output_text");
	if (!string::trim(text).empty())
		return text;
	return textField(messageJ, "refusal");
}


static std::string outputItemText(json_t* itemJ) {
	if (!json_is_object(itemJ))
		return "";
	json_t* typeJ = json_object_get(itemJ, "type");
	std::string type = json_is_string(typeJ) ? json_string_value(typeJ) : "";
	if (reasoningType(type))
		return "";
	std::string text = contentText(json_object_get(itemJ, "content"), 0);
	if (!string::trim(text).empty())
		return text;
	text = textField(itemJ, "output_text");
	if (!string::trim(text).empty())
		return text;
	std::string name = string::lowercase(type);
	if (name == "output_text" || name == "text" || name.empty())
		return textField(itemJ, "text");
	return "";
}


static std::string responseVisibleText(json_t* rootJ) {
	if (!json_is_object(rootJ))
		return "";
	json_t* choiceJ = json_array_get(json_object_get(rootJ, "choices"), 0);
	std::string text;
	if (json_is_object(choiceJ)) {
		text = messageVisibleText(json_object_get(choiceJ, "message"));
		if (string::trim(text).empty())
			text = textField(choiceJ, "text");
		if (string::trim(text).empty())
			text = textField(choiceJ, "output_text");
	}
	if (string::trim(text).empty())
		text = textField(rootJ, "output_text");
	if (!string::trim(text).empty())
		return string::trim(text);

	json_t* outputJ = json_object_get(rootJ, "output");
	if (!json_is_array(outputJ))
		return "";
	std::string joined;
	size_t index;
	json_t* itemJ;
	json_array_foreach(outputJ, index, itemJ) {
		std::string piece = outputItemText(itemJ);
		if (string::trim(piece).empty())
			continue;
		if (!joined.empty())
			joined += "\n";
		joined += piece;
	}
	return string::trim(joined);
}


static void appendObjectKeys(json_t* object, std::vector<std::string>& keys) {
	if (!json_is_object(object))
		return;
	void* iter = json_object_iter(object);
	while (iter) {
		const char* key = json_object_iter_key(iter);
		if (key && key[0]) {
			std::string name = key;
			std::string lower = string::lowercase(name);
			bool secret = lower == "authorization" || lower == "api_key" || lower == "apikey" || lower == "api-key";
			if (!secret) {
				bool found = false;
				for (const std::string& have : keys) {
					if (have == name) {
						found = true;
						break;
					}
				}
				if (!found)
					keys.push_back(name);
			}
		}
		iter = json_object_iter_next(object, iter);
	}
}


static std::string noTextMessage(json_t* rootJ) {
	std::vector<std::string> keys;
	json_t* choiceJ = json_array_get(json_object_get(rootJ, "choices"), 0);
	json_t* messageJ = json_is_object(choiceJ) ? json_object_get(choiceJ, "message") : NULL;
	appendObjectKeys(messageJ, keys);
	appendObjectKeys(choiceJ, keys);
	appendObjectKeys(rootJ, keys);
	json_t* contentJ = json_is_object(messageJ) ? json_object_get(messageJ, "content") : NULL;
	if (json_is_array(contentJ)) {
		size_t index;
		json_t* partJ;
		json_array_foreach(contentJ, index, partJ) {
			appendObjectKeys(partJ, keys);
			if (index >= 2)
				break;
		}
	}
	else if (json_is_object(contentJ)) {
		appendObjectKeys(contentJ, keys);
	}
	json_t* outputJ = json_object_get(rootJ, "output");
	if (json_is_array(outputJ))
		appendObjectKeys(json_array_get(outputJ, 0), keys);
	if (keys.empty())
		return "The response has no text.";

	std::string sentence = "JSON keys:";
	int words = 2;
	for (size_t i = 0; i < keys.size(); i++) {
		bool more = i + 1 < keys.size();
		int need = more ? 3 : 1;
		if (words + need > 25) {
			sentence += " and more.";
			return "The response has no text. " + sentence;
		}
		sentence += " " + keys[i];
		if (more)
			sentence += ",";
		words += 1;
	}
	sentence += ".";
	return "The response has no text. " + sentence;
}


static bool boundedFamily(const std::string& id, const char* family) {
	std::string needle = family;
	size_t pos = 0;
	while ((pos = id.find(needle, pos)) != std::string::npos) {
		if (pos == 0 || id[pos - 1] == '/' || id[pos - 1] == ':' || id[pos - 1] == '-' || id[pos - 1] == '_' || id[pos - 1] == ' ')
			return true;
		pos += 1;
	}
	return false;
}


static bool modelUsesFixedDefaults(const std::string& model) {
	std::string id = string::lowercase(string::trim(model));
	if (id.find("luna") != std::string::npos)
		return true;
	const char* families[] = {"gpt-5", "gpt-4.1", "o1", "o3", "o4"};
	for (const char* family : families) {
		if (boundedFamily(id, family))
			return true;
	}
	return false;
}


static bool modelUsesCompletionTokenLimit(const std::string& model) {
	return modelUsesFixedDefaults(model);
}


static bool modelOmitsTemperature(const std::string& model) {
	return modelUsesFixedDefaults(model);
}


static bool modelUsesLowReasoning(const std::string& model) {
	return modelUsesFixedDefaults(model);
}


RequestOptions defaultRequestOptions(const std::string& model) {
	RequestOptions options;
	options.completionTokens = modelUsesCompletionTokenLimit(model);
	options.includeTemperature = !modelOmitsTemperature(model);
	options.lowReasoning = modelUsesLowReasoning(model);
	return options;
}


static bool tokenFieldFromError(const std::string& body, bool* completionTokens) {
	std::string text = string::lowercase(body);
	if (text.find("unsupported parameter") == std::string::npos)
		return false;
	bool askCompletion = text.find("use 'max_completion_tokens'") != std::string::npos
		|| text.find("use \"max_completion_tokens\"") != std::string::npos
		|| text.find("use max_completion_tokens") != std::string::npos;
	bool askMax = text.find("use 'max_tokens'") != std::string::npos
		|| text.find("use \"max_tokens\"") != std::string::npos
		|| text.find("use max_tokens") != std::string::npos;
	if (askCompletion == askMax)
		return false;
	*completionTokens = askCompletion;
	return true;
}


static bool temperatureDefaultOnlyError(const std::string& body) {
	std::string text = string::lowercase(body);
	return text.find("temperature") != std::string::npos
		&& text.find("does not support") != std::string::npos
		&& text.find("only the default") != std::string::npos
		&& text.find("is supported") != std::string::npos;
}


static bool reasoningEffortRejected(const std::string& body) {
	std::string text = string::lowercase(body);
	if (text.find("reasoning_effort") == std::string::npos)
		return false;
	return text.find("unsupported") != std::string::npos
		|| text.find("not supported") != std::string::npos
		|| text.find("unknown") != std::string::npos
		|| text.find("does not support") != std::string::npos
		|| text.find("invalid") != std::string::npos;
}


std::string chatRequestBody(const std::string& model, const std::vector<ChatMessage>& messages, bool permute, const RequestOptions& options) {
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "model", json_string(model.c_str()));
	if (options.includeTemperature)
		json_object_set_new(rootJ, "temperature", json_real(permute ? 0.85 : 0.2));
	if (options.lowReasoning)
		json_object_set_new(rootJ, "reasoning_effort", json_string("low"));
	const char* limitField = options.completionTokens ? "max_completion_tokens" : "max_tokens";
	int limit = options.completionTokens ? COMPLETION_TOKEN_BUDGET : (permute ? 3200 : 1400);
	json_object_set_new(rootJ, limitField, json_integer(limit));

	json_t* messagesJ = json_array();
	for (const ChatMessage& msg : messages) {
		json_t* msgJ = json_object();
		json_object_set_new(msgJ, "role", json_string(msg.role.c_str()));
		json_object_set_new(msgJ, "content", json_stringn(msg.content.c_str(), msg.content.size()));
		json_array_append_new(messagesJ, msgJ);
	}
	json_object_set_new(rootJ, "messages", messagesJ);

	char* reqStr = json_dumps(rootJ, JSON_COMPACT);
	json_decref(rootJ);
	if (!reqStr)
		return "";
	std::string body = reqStr;
	std::free(reqStr);
	return body;
}


ModelCallResult parseHttpModelResponse(long httpStatus, const std::string& error, const std::string& response) {
	ModelCallResult out;
	if (!error.empty()) {
		out.text = "The request failed. " + error;
		return out;
	}

	json_error_t jsonError;
	json_t* responseJ = json_loads(response.c_str(), 0, &jsonError);
	if (!responseJ) {
		out.text = "The response is not valid.";
		return out;
	}
	DEFER({json_decref(responseJ);});

	json_t* errorJ = json_object_get(responseJ, "error");
	if (json_is_object(errorJ)) {
		json_t* messageJ = json_object_get(errorJ, "message");
		out.text = "The request failed.";
		if (json_is_string(messageJ))
			out.text += " " + std::string(json_string_value(messageJ));
		return out;
	}
	if (httpStatus >= 400) {
		out.text = string::f("The request failed. HTTP %ld.", httpStatus);
		return out;
	}

	std::string content = responseVisibleText(responseJ);
	if (content.empty()) {
		out.text = noTextMessage(responseJ);
		return out;
	}
	out.ok = true;
	out.text = content;
	return out;
}


ModelCallResult callModelOnce(
	const std::string& url,
	const std::string& key,
	const std::string& model,
	const std::vector<ChatMessage>& messages,
	bool permute,
	RequestOptions& options) {
	ModelCallResult fail;
	try {
		for (int attempt = 0; attempt < 3; attempt++) {
			std::string body = chatRequestBody(model, messages, permute, options);
			if (body.empty()) {
				fail.text = "The request failed.";
				return fail;
			}

			std::map<std::string, std::string> headers;
			headers["Accept"] = "application/json";
			headers["Content-Type"] = "application/json";
			if (!key.empty())
				headers["Authorization"] = "Bearer " + key;

			long httpStatus = 0;
			std::string error;
			std::string response = network::request(network::METHOD_POST, url, body, headers, 90, &httpStatus, &error);
			if (attempt < 2 && httpStatus >= 400) {
				bool retry = false;
				bool nextCompletion = options.completionTokens;
				if (tokenFieldFromError(response, &nextCompletion) && nextCompletion != options.completionTokens) {
					options.completionTokens = nextCompletion;
					retry = true;
				}
				if (options.includeTemperature && temperatureDefaultOnlyError(response)) {
					options.includeTemperature = false;
					retry = true;
				}
				if (options.lowReasoning && reasoningEffortRejected(response)) {
					options.lowReasoning = false;
					retry = true;
				}
				if (retry)
					continue;
			}
			return parseHttpModelResponse(httpStatus, error, response);
		}
	}
	catch (const std::exception&) {
		fail.text = "The request failed.";
		return fail;
	}
	catch (...) {
		fail.text = "The request failed.";
		return fail;
	}
	fail.text = "The request failed.";
	return fail;
}


void runAnalyzeWorker(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt) {
	RequestOptions options = defaultRequestOptions(model);
	std::vector<ChatMessage> messages = {
		{"system", systemPrompt},
		{"user", userPrompt}
	};
	ModelCallResult res = callModelOnce(url, key, model, messages, false, options);
	std::lock_guard<std::mutex> lock(job->mutex);
	job->busy = false;
	if (job->cancelled)
		return;
	JobEvent ev;
	ev.type = res.ok ? JobEventType::Done : JobEventType::Failed;
	ev.permute = false;
	ev.text = res.text;
	job->events.push_back(ev);
}


void runPermuteWorker(std::shared_ptr<Job> job, std::string url, std::string key, std::string model, std::string systemPrompt, std::string userPrompt) {
	RequestOptions options = defaultRequestOptions(model);
	std::vector<ChatMessage> messages = {
		{"system", systemPrompt},
		{"user", userPrompt}
	};

	for (int round = 1; round <= MAX_PERMUTE_ROUNDS; round++) {
		{
			std::lock_guard<std::mutex> lock(job->mutex);
			if (job->cancelled) {
				job->busy = false;
				return;
			}
		}

		ModelCallResult res = callModelOnce(url, key, model, messages, true, options);

		if (!res.ok) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->busy = false;
			if (!job->cancelled) {
				JobEvent ev;
				ev.type = JobEventType::Failed;
				ev.permute = true;
				ev.roundNumber = round;
				ev.text = res.text;
				job->events.push_back(ev);
			}
			return;
		}

		messages.push_back({"assistant", res.text});

		std::string nextFeedback;
		bool continueRound = false;
		{
			std::unique_lock<std::mutex> lock(job->mutex);
			if (job->cancelled) {
				job->busy = false;
				return;
			}
			job->roundExecuted = false;
			job->continueNextRound = false;
			job->nextUserFeedback.clear();

			JobEvent ev;
			ev.type = JobEventType::RoundReady;
			ev.permute = true;
			ev.roundNumber = round;
			ev.text = res.text;
			job->events.push_back(ev);

			job->cv.wait(lock, [&]() {
				return job->roundExecuted || job->cancelled;
			});

			if (job->cancelled) {
				job->busy = false;
				return;
			}
			continueRound = job->continueNextRound;
			nextFeedback = job->nextUserFeedback;
		}

		if (!continueRound || round >= MAX_PERMUTE_ROUNDS) {
			std::lock_guard<std::mutex> lock(job->mutex);
			job->busy = false;
			if (!job->cancelled) {
				JobEvent ev;
				ev.type = JobEventType::Done;
				ev.permute = true;
				ev.roundNumber = round;
				job->events.push_back(ev);
			}
			return;
		}

		messages.push_back({"user", nextFeedback});
	}

	std::lock_guard<std::mutex> lock(job->mutex);
	job->busy = false;
	if (!job->cancelled) {
		JobEvent ev;
		ev.type = JobEventType::Done;
		ev.permute = true;
		ev.roundNumber = MAX_PERMUTE_ROUNDS;
		job->events.push_back(ev);
	}
}

} // namespace studio_engineer
