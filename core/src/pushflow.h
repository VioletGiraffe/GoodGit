#pragma once

#include "repository.h"
#include "vcsprocess.h"

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QStringConverter>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

class ConsoleLog;
class UserPrompts;

// One repository's pushes, each from its plan to its last step: the confirmations, the push locks of the repository
// and of the submodules it writes, the steps, the offer to set a missing upstream. The output goes to a ConsoleLog.
// Holds the push lock itself, so the view it serves must not close while running().
class PushFlow final : public QObject
{
	Q_OBJECT

public:
	// Each running step is a connection to a remote, and a process out of the queue every query shares (Vcs::run)
	static constexpr int MaxParallelSteps = 4;

	// `prompts` and `log` must outlive this object
	PushFlow(std::shared_ptr<Repository> repo, UserPrompts& prompts, ConsoleLog& log);

	// Runs the steps the repository plans, logged as one console session: each once the steps it waits for have succeeded
	// (PushStep::prerequisites), up to MaxParallelSteps at once.
	// After a failure no further step starts. Once the running ones have ended, the push ends too, unless an upstream is all the
	// failed steps lack: each is then offered one and retried if the user accepts. The push goes on if every offer is accepted,
	// and ends after the retries otherwise.
	// Each attempt at a step is one log entry, in the order the attempts started: the output of one started later is held until
	// its entry opens.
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
	// Starts the steps whose prerequisites have succeeded, in plan order, while fewer than MaxParallelSteps run.
	// While a step stands failed, only the retries the user accepted.
	void startReadySteps();
	[[nodiscard]] bool anyStepFailed() const;
	void startStep(size_t index);
	void stepEnded(size_t index, const ProcessResult& result);
	// Only called once a step has failed and none runs: a prompt runs an event loop, in which a running step would end.
	// Where an upstream is all the failed steps lack, offers each one and starts the retries of those accepted.
	// With nothing to retry, ends the push and reports the failures.
	void settleFailedSteps();
	// Offers to set `upstream` for the step's branch
	[[nodiscard]] bool confirmSettingUpstream(size_t index, const QString& upstream);
	void openLogEntry(size_t index);
	// Closes the open log entry once its step has ended, then every entry after it whose step has ended too
	void closeEndedLogEntries();
	void appendVerdict(const ProcessResult& result);
	void showError(const QString& title, const QString& details);

private:
	// One planned step as the running push has it
	struct StepRun
	{
		enum class State : uint8_t { NotStarted, Running, Succeeded, Failed };

		State state = State::NotStarted;
		bool setUpstream = false; // set for the retry of a step that reported no upstream
		bool upstreamDeclined = false; // the step failed for want of an upstream, and the user declined the offer to set one
		ProcessResult result;     // of the attempt that ended last
		QStringConverter::Encoding outputEncoding = QStringConverter::Utf8;
		QByteArray heldOutput;    // arrived while the log was on a step started earlier
	};

	const std::shared_ptr<Repository> _repo;
	UserPrompts& _prompts;
	ConsoleLog& _log;
	std::vector<PushStep> _pushSteps; // the running push's plan
	std::vector<StepRun> _stepRuns;   // one per planned step
	// The steps started whose log entries are not closed yet, in the order they started. The first one's entry is open.
	std::deque<size_t> _logOrder;
	int _runningSteps = 0;
	std::vector<std::shared_ptr<Repository>> _pushedSubmodules; // their push locks are held until the push ends
};
