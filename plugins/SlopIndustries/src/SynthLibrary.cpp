#include "SynthLibrary.hpp"

#include "PdfExtract.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <chrono>
#include <sys/stat.h>
#include <thread>

#include <asset.hpp>
#include <logger.hpp>
#include <string.hpp>
#include <system.hpp>


using namespace rack;

namespace studio_engineer {
namespace {

std::string toLowerAscii(std::string s) {
	for (char& c : s) {
		if (c >= 'A' && c <= 'Z')
			c = char(c - 'A' + 'a');
	}
	return s;
}


std::vector<std::string> tokenize(const std::string& text) {
	std::vector<std::string> terms;
	std::string cur;
	for (unsigned char ch : text) {
		if (std::isalnum(ch) || ch == '_' || ch == '/') {
			cur.push_back(char(std::tolower(ch)));
			continue;
		}
		if (!cur.empty()) {
			if (cur.size() > 1)
				terms.push_back(cur);
			cur.clear();
		}
	}
	if (!cur.empty() && cur.size() > 1)
		terms.push_back(cur);
	return terms;
}


bool isLibraryExt(const std::string& ext) {
	std::string lower = toLowerAscii(ext);
	return lower == ".txt" || lower == ".md" || lower == ".pdf";
}


uint64_t fileMtime(const std::string& path) {
	struct stat st;
	if (::stat(path.c_str(), &st) != 0)
		return 0;
#if defined ARCH_MAC
	return (uint64_t) st.st_mtimespec.tv_sec;
#else
	return (uint64_t) st.st_mtime;
#endif
}


std::string bytesToString(const std::vector<uint8_t>& bytes) {
	return std::string(bytes.begin(), bytes.end());
}


std::string readTextFile(const std::string& path) {
	try {
		return bytesToString(system::readFile(path));
	}
	catch (...) {
		return "";
	}
}


void writeTextFile(const std::string& path, const std::string& text) {
	try {
		std::vector<uint8_t> bytes(text.begin(), text.end());
		system::writeFile(path, bytes);
	}
	catch (...) {
	}
}


std::string headingLocator(const std::string& chunk) {
	size_t pos = 0;
	while (pos < chunk.size()) {
		size_t lineEnd = chunk.find('\n', pos);
		std::string line = (lineEnd == std::string::npos) ? chunk.substr(pos) : chunk.substr(pos, lineEnd - pos);
		std::string trimmed = string::trim(line);
		if (trimmed.size() >= 3 && trimmed[0] == '#' && trimmed[1] == ' ')
			return "§ " + string::trim(trimmed.substr(2));
		if (trimmed.size() >= 4 && trimmed[0] == '#' && trimmed[1] == '#' && trimmed[2] == ' ')
			return "§ " + string::trim(trimmed.substr(3));
		if (lineEnd == std::string::npos)
			break;
		pos = lineEnd + 1;
	}
	return "";
}


std::string pageLocator(const std::string& chunk) {
	size_t marker = chunk.find("[[page ");
	if (marker == std::string::npos)
		return "";
	size_t numStart = marker + 7;
	size_t numEnd = numStart;
	while (numEnd < chunk.size() && chunk[numEnd] >= '0' && chunk[numEnd] <= '9')
		numEnd++;
	if (numEnd == numStart)
		return "";
	return "p. " + chunk.substr(numStart, numEnd - numStart);
}


std::string cachePathFor(const std::string& pdfPath) {
	return pdfPath + ".slopcache";
}

} // namespace


SynthLibrary& SynthLibrary::shared() {
	static SynthLibrary lib;
	return lib;
}


std::string SynthLibrary::libraryPath() {
	return asset::user("library");
}


void SynthLibrary::ensureLibraryDir() {
	std::string path = libraryPath();
	if (system::isDirectory(path))
		return;
	system::createDirectories(path);
	INFO("Sloppy Studio Engineer created the synthesis library folder at %s", path.c_str());
}


void SynthLibrary::clearIndex() {
	chunks.clear();
	inverted.clear();
	docFreq.clear();
	docs.clear();
	avgDocLen = 0.0;
}


void SynthLibrary::addChunk(const std::string& volume, const std::string& locator, const std::string& text) {
	std::string trimmed = string::trim(text);
	if (trimmed.size() < 40)
		return;
	Chunk chunk;
	chunk.volume = volume;
	chunk.locator = locator;
	chunk.text = trimmed;
	chunk.terms = tokenize(trimmed);
	if (chunk.terms.empty())
		return;
	chunks.push_back(chunk);
}


void SynthLibrary::indexText(const std::string& volume, const std::string& text) {
	if (text.empty())
		return;
	const size_t target = 1000;
	const size_t overlap = 180;
	size_t i = 0;
	while (i < text.size()) {
		size_t end = std::min(text.size(), i + target);
		if (end < text.size()) {
			size_t breakAt = text.find_last_of("\n.!? ", end);
			if (breakAt != std::string::npos && breakAt > i + target / 2)
				end = breakAt + 1;
		}
		std::string piece = text.substr(i, end - i);
		std::string locator = pageLocator(piece);
		if (locator.empty())
			locator = headingLocator(piece);
		if (locator.empty())
			locator = string::f("chunk %d", (int) chunks.size() + 1);
		addChunk(volume, locator, piece);
		if (end >= text.size())
			break;
		if (end <= i + overlap)
			i = end;
		else
			i = end - overlap;
	}
}


void SynthLibrary::finalizeIndex() {
	inverted.clear();
	docFreq.clear();
	double totalLen = 0.0;
	for (int i = 0; i < (int) chunks.size(); i++) {
		totalLen += (double) chunks[i].terms.size();
		std::unordered_map<std::string, int> seen;
		for (const std::string& term : chunks[i].terms) {
			inverted[term].push_back(i);
			seen[term] = 1;
		}
		for (const auto& kv : seen)
			docFreq[kv.first] += 1;
	}
	avgDocLen = chunks.empty() ? 0.0 : (totalLen / (double) chunks.size());
}


std::string SynthLibrary::readCachedPdf(const std::string& path, uint64_t mtime, uint64_t size) const {
	std::string cachePath = cachePathFor(path);
	std::string raw = readTextFile(cachePath);
	if (raw.empty())
		return "";
	size_t nl = raw.find('\n');
	if (nl == std::string::npos)
		return "";
	std::string header = raw.substr(0, nl);
	std::string expect = string::f("%llu %llu", (unsigned long long) mtime, (unsigned long long) size);
	if (header != expect)
		return "";
	return raw.substr(nl + 1);
}


void SynthLibrary::writeCachedPdf(const std::string& path, uint64_t mtime, uint64_t size, const std::string& text) const {
	std::string cachePath = cachePathFor(path);
	std::string payload = string::f("%llu %llu\n", (unsigned long long) mtime, (unsigned long long) size) + text;
	writeTextFile(cachePath, payload);
}


std::string SynthLibrary::loadDocumentText(const std::string& path, const std::string& ext, uint64_t mtime, uint64_t size) {
	std::string lower = toLowerAscii(ext);
	if (lower == ".txt" || lower == ".md")
		return readTextFile(path);
	if (lower != ".pdf")
		return "";
	std::string cached = readCachedPdf(path, mtime, size);
	if (!cached.empty())
		return cached;
	// PDFKit extraction. Callers must keep this off the audio and UI threads.
	std::string extracted = extractPdfText(path);
	if (!extracted.empty())
		writeCachedPdf(path, mtime, size, extracted);
	return extracted;
}


uint64_t SynthLibrary::scanFingerprint(const std::vector<DocMeta>& scanned) const {
	uint64_t h = 1469598103934665603ull;
	for (const DocMeta& doc : scanned) {
		for (unsigned char c : doc.path) {
			h ^= c;
			h *= 1099511628211ull;
		}
		h ^= doc.mtime + 0x9e3779b97f4a7c15ull;
		h *= 1099511628211ull;
		h ^= doc.size + 0x9e3779b97f4a7c15ull;
		h *= 1099511628211ull;
	}
	h ^= (uint64_t) scanned.size();
	return h;
}


std::vector<SynthLibrary::DocMeta> SynthLibrary::scanLibraryDocs() const {
	std::vector<DocMeta> scanned;
	std::vector<std::string> entries = system::getEntries(libraryPath(), 8);
	for (const std::string& path : entries) {
		if (system::isDirectory(path))
			continue;
		std::string ext = system::getExtension(path);
		if (!isLibraryExt(ext))
			continue;
		if (string::endsWith(path, ".slopcache"))
			continue;
		DocMeta meta;
		meta.path = path;
		meta.mtime = fileMtime(path);
		meta.size = system::getFileSize(path);
		scanned.push_back(meta);
	}
	std::sort(scanned.begin(), scanned.end(), [](const DocMeta& a, const DocMeta& b) {
		return a.path < b.path;
	});
	return scanned;
}


void SynthLibrary::rebuild() {
	ensureLibraryDir();
	bool expected = false;
	if (!indexing.compare_exchange_strong(expected, true))
		return;

	std::vector<DocMeta> scanned = scanLibraryDocs();

	// Load document text outside the index mutex so PDF extraction does not block search.
	struct LoadedDoc {
		DocMeta meta;
		std::string text;
	};
	std::vector<LoadedDoc> loaded;
	loaded.reserve(scanned.size());
	for (const DocMeta& doc : scanned) {
		LoadedDoc item;
		item.meta = doc;
		item.text = loadDocumentText(doc.path, system::getExtension(doc.path), doc.mtime, doc.size);
		loaded.push_back(item);
	}

	{
		std::lock_guard<std::mutex> lock(mutex);
		clearIndex();
		docs = scanned;
		for (const LoadedDoc& item : loaded) {
			if (item.text.empty())
				continue;
			indexText(system::getFilename(item.meta.path), item.text);
		}
		finalizeIndex();
		lastScanFingerprint = scanFingerprint(docs);
		INFO("SynthLibrary indexed %d document(s) into %d chunk(s).", (int) docs.size(), (int) chunks.size());
	}
	indexing = false;
}


void SynthLibrary::startBackgroundIndex() {
	ensureLibraryDir();
	bool expected = false;
	if (!indexing.compare_exchange_strong(expected, true))
		return;
	// Release the gate; rebuild() will take it again.
	indexing = false;
	std::thread([]() {
		SynthLibrary::shared().rebuild();
	}).detach();
}


void SynthLibrary::refreshIfNeeded() {
	ensureLibraryDir();
	std::vector<DocMeta> scanned = scanLibraryDocs();
	uint64_t fp = scanFingerprint(scanned);
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (fp == lastScanFingerprint && !chunks.empty())
			return;
	}
	startBackgroundIndex();
}


std::vector<LibraryHit> SynthLibrary::search(const std::string& query, int topK) {
	refreshIfNeeded();
	// Cold start: rebuild once so Ask/Permute get citations. Cached PDFs keep this fast.
	if (chunkCount() == 0) {
		if (!isIndexing())
			rebuild();
		else {
			for (int i = 0; i < 100 && isIndexing(); i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	}

	std::lock_guard<std::mutex> lock(mutex);
	std::vector<LibraryHit> hits;
	if (chunks.empty() || topK <= 0)
		return hits;

	std::vector<std::string> qTerms = tokenize(query);
	if (qTerms.empty())
		return hits;

	const double k1 = 1.2;
	const double b = 0.75;
	const double N = (double) chunks.size();
	std::vector<float> scores(chunks.size(), 0.f);

	for (const std::string& term : qTerms) {
		auto it = inverted.find(term);
		if (it == inverted.end())
			continue;
		int df = 0;
		auto dfIt = docFreq.find(term);
		if (dfIt != docFreq.end())
			df = dfIt->second;
		if (df <= 0)
			continue;
		double idf = std::log(((N - (double) df + 0.5) / ((double) df + 0.5)) + 1.0);
		std::unordered_map<int, int> tf;
		for (int idx : it->second)
			tf[idx] += 1;
		for (const auto& kv : tf) {
			int idx = kv.first;
			double f = (double) kv.second;
			double dl = (double) chunks[idx].terms.size();
			double denom = f + k1 * (1.0 - b + b * (dl / std::max(1.0, avgDocLen)));
			scores[idx] += (float) (idf * ((f * (k1 + 1.0)) / std::max(1e-6, denom)));
		}
	}

	std::vector<int> order;
	for (int i = 0; i < (int) scores.size(); i++) {
		if (scores[i] > 0.f)
			order.push_back(i);
	}
	std::sort(order.begin(), order.end(), [&](int a, int b) {
		if (scores[a] != scores[b])
			return scores[a] > scores[b];
		return a < b;
	});
	int limit = std::min(topK, (int) order.size());
	for (int i = 0; i < limit; i++) {
		const Chunk& chunk = chunks[order[i]];
		LibraryHit hit;
		hit.volume = chunk.volume;
		hit.locator = chunk.locator;
		hit.excerpt = chunk.text;
		if (hit.excerpt.size() > 480)
			hit.excerpt = hit.excerpt.substr(0, 477) + "...";
		hit.score = scores[order[i]];
		hits.push_back(hit);
	}
	return hits;
}


int SynthLibrary::documentCount() const {
	std::lock_guard<std::mutex> lock(mutex);
	return (int) docs.size();
}


int SynthLibrary::chunkCount() const {
	std::lock_guard<std::mutex> lock(mutex);
	return (int) chunks.size();
}


bool SynthLibrary::isIndexing() const {
	return indexing.load();
}


std::string formatLibraryHits(const std::string& query, const std::vector<LibraryHit>& hits) {
	if (hits.empty()) {
		return string::f("Library search for \"%s\" returned no matches.", query.c_str());
	}
	std::string out = string::f("Library search for \"%s\":\n", query.c_str());
	for (int i = 0; i < (int) hits.size(); i++) {
		const LibraryHit& hit = hits[i];
		out += string::f("%d) %s, %s\n", i + 1, hit.volume.c_str(), hit.locator.c_str());
		out += hit.excerpt;
		out += "\n\n";
	}
	return string::trim(out);
}

} // namespace studio_engineer
