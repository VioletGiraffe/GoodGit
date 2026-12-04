#pragma once

#include "launchrequest.h"

#include <functional>

// Provides the Finder services Info.plist declares, Commit in GoodGit and History in GoodGit (doc/repositories.md).
// `openRequest` runs from the event loop, after the service call has returned to Finder.
void provideFinderServices(std::function<void(const LaunchRequest&)> openRequest);
