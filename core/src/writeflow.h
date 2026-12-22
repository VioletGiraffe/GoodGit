#pragma once

#include "repository.h"

class UserPrompts;

// What the write flows of every view share

// True when `repository` no longer matches `stamp` (Repository::stateMatches()).
// Tells the user through `prompts` and queues a refresh before returning true.
[[nodiscard]] bool stateMovedSince(UserPrompts& prompts, Repository& repository, const Repository::StateStamp& stamp);
