#include "finderservices_mac.h"

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
RESTORE_COMPILER_WARNINGS

#import <AppKit/AppKit.h>

#include <utility>

namespace {

std::function<void(const LaunchRequest&)> openRequestHandler;

void openSelectedItems(NSPasteboard* pasteboard, LaunchRequest::Kind kind)
{
	NSArray<NSURL*>* urls = [pasteboard readObjectsForClasses:@[ NSURL.class ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey: @YES }];
	LaunchRequest request{ .kind = kind };
	for (NSURL* url in urls)
		request.paths << QString::fromNSString(url.path);
	if (request.paths.isEmpty())
		return;
	if (kind == LaunchRequest::Kind::Commit)
		request.paths.resize(1); // the first item, as the Explorer menu does

	// Activated so that the windows the service opens show in front of Finder
	if (@available(macOS 14, *))
		[NSApp activate];
	else
		[NSApp activateIgnoringOtherApps:YES];

	// Queued: Finder waits for the service call to return, and opening may show a modal dialog
	QMetaObject::invokeMethod(qApp, [request] { openRequestHandler(request); }, Qt::QueuedConnection);
}

} // namespace

@interface GoodGitServicesProvider : NSObject
@end

// The method names are the NSMessage values in Info.plist
@implementation GoodGitServicesProvider

- (void)commitInGoodGit:(NSPasteboard*)pasteboard userData:(NSString*)userData error:(NSString**)error
{
	openSelectedItems(pasteboard, LaunchRequest::Kind::Commit);
}

- (void)historyInGoodGit:(NSPasteboard*)pasteboard userData:(NSString*)userData error:(NSString**)error
{
	openSelectedItems(pasteboard, LaunchRequest::Kind::History);
}

@end

void provideFinderServices(std::function<void(const LaunchRequest&)> openRequest)
{
	openRequestHandler = std::move(openRequest);

	// Never released: it serves until the process exits
	static GoodGitServicesProvider* const provider = [[GoodGitServicesProvider alloc] init];
	NSApp.servicesProvider = provider;
}
