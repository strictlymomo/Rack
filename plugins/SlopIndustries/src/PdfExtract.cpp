#include "PdfExtract.hpp"

#include <arch.hpp>

#if !defined ARCH_MAC

namespace studio_engineer {

std::string extractPdfText(const std::string& path) {
	(void) path;
	return "";
}

} // namespace studio_engineer

#endif
