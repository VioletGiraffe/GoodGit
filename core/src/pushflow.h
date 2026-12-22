#pragma once

#include "repository.h"

#include <memory>
#include <vector>

class ConsoleLog;
class UserPrompts;

// One repository's pushes, each from its plan to its last step: the confirmations, the push locks of the repository
// and of the submodules it writes, the steps in order, the offer to set a missing upstream. The output goes to a ConsoleLog.
// Holds the push lock itself, so the view it serves must not close while running().
class PushFlow final : public QObject
{
	Q_OBJECT

public:
	// `prompts` and `log` must outlive this object
	PushFlow(std::shared_ptr<Repository> repo, UserPrompts& prompts, ConsoleLog& log);

	// Runs the steps the repository plans one after another, logged as one console session. The first
	// failure ends the push.
	// Requires no push in flight: every control that starts one is disabled during one.
	// `upToCommit`: see Repository::planPush.
	void start(PushMode mode, const QString& upToCommit = {});
	[[nodiscard]] bool running() const;

signals:
	// Before each step's log entry opens: a view that keeps the log hidden shows it now
	void stepStarting();
	// The push flow ended, finished or failed. The repositories it wrote report it through their change watches.
	void ended();

private:
	// Takes the push lock of every submodule the planned push writes, all or none. A busy one is reported, and
	// nothing is locked.
	[[nodiscard]] bool lockPushedSubmodules();
	// Ends the push flow, finished or failed: this repository's push lock and the submodules'
	void endPush();
	// After this repository's own push: the header's ahead count
	void refreshAfterPush();
	// Before a one-by-one push of the planned steps: each push of a commit can start a CI run
	[[nodiscard]] bool confirmOneByOnePush();
	// Before a push up to `commit`: a context menu item publishes from one click
	[[nodiscard]] bool confirmPushUpTo(const QString& commit);
	void runPushStep(size_t index, bool setUpstream);
	// Offers to set `upstream` for the step's branch and retries if accepted. Returns whether the push
	// goes on.
	bool offerUpstreamThenRetry(size_t index, const QString& upstream);
	void closePushLogEntry(const ProcessResult& result);
	void showError(const QString& title, const QString& details);

private:
	const std::shared_ptr<Repository> _repo;
	UserPrompts& _prompts;
	ConsoleLog& _log;
	std::vector<PushStep> _pushSteps; // the running push's plan
	std::vector<std::shared_ptr<Repository>> _pushedSubmodules; // their push locks are held until the push ends
};
