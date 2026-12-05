#pragma once

#include <functional>
#include <string>
#include <vector>

#include "SynthLibrary.hpp"


namespace studio_engineer {

struct ToolResult {
	bool ok = false;
	std::string name;
	std::string text;
	std::vector<LibraryHit> libraryHits;
};


/** Minimal tool dispatch surface for Plan 2 to expand.
Currently hosts search_library. Later plans add list_modules, inspect_module, measure_signal.
*/
struct ToolRouter {
	static ToolRouter& shared();

	ToolResult call(const std::string& name, const std::string& argumentJsonOrQuery);
	ToolResult searchLibrary(const std::string& query, int topK = 5);

	/** Optional UI hook: Studio Engineer attaches a listener to emit Research CoT steps. */
	std::function<void(const std::string& query, const std::vector<LibraryHit>& hits, const std::string& detail)> onLibrarySearch;
};

} // namespace studio_engineer
