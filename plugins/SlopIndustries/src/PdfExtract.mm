#import <Foundation/Foundation.h>
#import <PDFKit/PDFKit.h>

#include "PdfExtract.hpp"


namespace studio_engineer {

std::string extractPdfText(const std::string& path) {
	@autoreleasepool {
		NSString* nsPath = [NSString stringWithUTF8String:path.c_str()];
		if (!nsPath)
			return "";
		NSURL* url = [NSURL fileURLWithPath:nsPath];
		if (!url)
			return "";
		PDFDocument* doc = [[PDFDocument alloc] initWithURL:url];
		if (!doc)
			return "";
		NSMutableString* out = [NSMutableString string];
		NSUInteger pages = doc.pageCount;
		for (NSUInteger i = 0; i < pages; i++) {
			PDFPage* page = [doc pageAtIndex:i];
			if (!page)
				continue;
			NSString* pageText = [page string];
			if (!pageText || pageText.length == 0)
				continue;
			if (out.length > 0)
				[out appendString:@"\n\n"];
			[out appendFormat:@"[[page %lu]]\n%@", (unsigned long) (i + 1), pageText];
		}
		if (out.length == 0)
			return "";
		return std::string([out UTF8String]);
	}
}

} // namespace studio_engineer
