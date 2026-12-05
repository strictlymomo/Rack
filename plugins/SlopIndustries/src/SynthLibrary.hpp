#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>


namespace studio_engineer {

struct LibraryHit {
	std::string volume;
	std::string locator; // "p. 12" or "§ Heading"
	std::string excerpt;
	float score = 0.f;
};


struct SynthLibrary {
	static SynthLibrary& shared();

	/** Creates the user library folder when it is absent. */
	static std::string libraryPath();
	static void ensureLibraryDir();

	/** Starts a background rescan. PDF extraction runs on that worker thread. */
	void startBackgroundIndex();
	/** Rebuilds the index when files change. Schedules work off the UI thread. */
	void refreshIfNeeded();
	/** Forces a full rescan on the calling thread. Prefer startBackgroundIndex(). */
	void rebuild();

	std::vector<LibraryHit> search(const std::string& query, int topK = 5);
	int documentCount() const;
	int chunkCount() const;
	bool isIndexing() const;

private:
	struct Chunk {
		std::string volume;
		std::string locator;
		std::string text;
		std::vector<std::string> terms;
	};

	struct DocMeta {
		std::string path;
		uint64_t mtime = 0;
		uint64_t size = 0;
	};

	mutable std::mutex mutex;
	std::vector<Chunk> chunks;
	std::unordered_map<std::string, std::vector<int>> inverted;
	std::unordered_map<std::string, int> docFreq;
	std::vector<DocMeta> docs;
	double avgDocLen = 0.0;
	uint64_t lastScanFingerprint = 0;
	std::atomic<bool> indexing{false};

	void clearIndex();
	void indexText(const std::string& volume, const std::string& text);
	void addChunk(const std::string& volume, const std::string& locator, const std::string& text);
	void finalizeIndex();
	std::string loadDocumentText(const std::string& path, const std::string& ext, uint64_t mtime, uint64_t size);
	std::string readCachedPdf(const std::string& path, uint64_t mtime, uint64_t size) const;
	void writeCachedPdf(const std::string& path, uint64_t mtime, uint64_t size, const std::string& text) const;
	uint64_t scanFingerprint(const std::vector<DocMeta>& scanned) const;
	std::vector<DocMeta> scanLibraryDocs() const;
};

/** Formats search hits for prompts and Research step detail. */
std::string formatLibraryHits(const std::string& query, const std::vector<LibraryHit>& hits);

} // namespace studio_engineer
