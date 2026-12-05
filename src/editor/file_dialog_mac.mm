// The Save panel on macOS, run here and not through nativefiledialog-extended:
// that library answers with the panel's URL alone, and a panel was seen to
// keep the suggested name there after another was typed. This one reads the
// name field as well and says so when the two disagree.

#include "editor/file_dialog.h"

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <iostream>

namespace fx {

void macActivate(void* parentWindow)
{
	@autoreleasepool {
		// a program started from a terminal is not always the active one, and
		// keys go to a dialog only when it is
		[NSApp activateIgnoringOtherApps:YES];
		[(__bridge NSWindow*)parentWindow makeKeyAndOrderFront:nil];
	}
}

Picked macSavePanel(void* parentWindow, const std::string& title, const std::string& accept,
	const std::vector<FileFilter>& filters, const std::string& startDir, const std::string& defaultName, std::string& path)
{
	@autoreleasepool {
		NSWindow* parent = (__bridge NSWindow*)parentWindow;
		macActivate(parentWindow);

		NSSavePanel* panel = [NSSavePanel savePanel];
		[panel setExtensionHidden:NO];
		[panel setCanCreateDirectories:YES];
		[panel setAllowsOtherFileTypes:YES];
		NSMutableArray<UTType*>* types = [NSMutableArray array];
		for (const FileFilter& f : filters) {
			NSString* list = [NSString stringWithUTF8String:f.extensions.c_str()];
			for (NSString* extension in [list componentsSeparatedByString:@","])
				if (UTType* type = [UTType typeWithFilenameExtension:extension]) [types addObject:type];
		}
		if ([types count] > 0) [panel setAllowedContentTypes:types];
		if (!startDir.empty())
			[panel setDirectoryURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:startDir.c_str()] isDirectory:YES]];
		if (!defaultName.empty()) [panel setNameFieldStringValue:[NSString stringWithUTF8String:defaultName.c_str()]];
		if (!title.empty()) [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
		if (!accept.empty()) [panel setPrompt:[NSString stringWithUTF8String:accept.c_str()]];

		const NSModalResponse answer = [panel runModal];
		[parent makeKeyAndOrderFront:nil];
		if (answer != NSModalResponseOK)
			return Picked::Cancelled;

		NSURL* url = [panel URL];
		NSString* typed = [panel nameFieldStringValue];
		// the URL's name is the typed one, or that with the extension the
		// panel added ("fire.v2" gives "fire.v2.fxeffect")
		NSString* last = [url lastPathComponent];
		const bool same = [last isEqualToString:typed] || [[last stringByDeletingPathExtension] isEqualToString:typed];
		if ([typed length] > 0 && !same) {
			// the name in the field is what the user saw when they pressed Save
			std::cerr << "fxforge: the Save panel answered " << [[url path] UTF8String] << " with \""
					  << [typed UTF8String] << "\" in its name field; the field wins\n";
			url = [[url URLByDeletingLastPathComponent] URLByAppendingPathComponent:typed];
		}
		path = [[url path] UTF8String];
		return Picked::Yes;
	}
}

} // namespace fx
