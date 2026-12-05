#include "ToolRouter.hpp"

#include <string.hpp>


namespace studio_engineer {

ToolRouter& ToolRouter::shared() {
	static ToolRouter router;
	return router;
}


ToolResult ToolRouter::searchLibrary(const std::string& query, int topK) {
	ToolResult result;
	result.name = "search_library";
	std::string q = rack::string::trim(query);
	if (q.empty()) {
		result.text = "search_library needs a non-empty query.";
		return result;
	}
	result.libraryHits = SynthLibrary::shared().search(q, topK);
	result.text = formatLibraryHits(q, result.libraryHits);
	result.ok = !result.libraryHits.empty();
	if (onLibrarySearch)
		onLibrarySearch(q, result.libraryHits, result.text);
	return result;
}


ToolResult ToolRouter::call(const std::string& name, const std::string& argumentJsonOrQuery) {
	std::string tool = rack::string::trim(name);
	std::string arg = rack::string::trim(argumentJsonOrQuery);
	if (tool == "search_library") {
		// Accept raw query text or a tiny JSON object: {"query":"..."}.
		std::string query = arg;
		std::string key = "\"query\"";
		size_t keyPos = arg.find(key);
		if (keyPos != std::string::npos) {
			size_t colon = arg.find(':', keyPos + key.size());
			size_t quote1 = (colon == std::string::npos) ? std::string::npos : arg.find('"', colon + 1);
			size_t quote2 = (quote1 == std::string::npos) ? std::string::npos : arg.find('"', quote1 + 1);
			if (quote1 != std::string::npos && quote2 != std::string::npos && quote2 > quote1 + 1)
				query = arg.substr(quote1 + 1, quote2 - quote1 - 1);
		}
		return searchLibrary(query, 5);
	}
	ToolResult miss;
	miss.name = tool.empty() ? "unknown" : tool;
	miss.text = "Unknown tool: " + miss.name;
	return miss;
}

} // namespace studio_engineer
