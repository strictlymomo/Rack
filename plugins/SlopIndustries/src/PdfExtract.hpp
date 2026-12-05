#pragma once

#include <string>


namespace studio_engineer {

/** Extracts plain text from a PDF. Call this only from a worker thread. */
std::string extractPdfText(const std::string& path);

} // namespace studio_engineer
