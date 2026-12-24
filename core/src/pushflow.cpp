#include "pushflow.h"
#include "consolelog.h"
#include "repositoryfactory.h"
#include "userprompts.h"

#include "assert/advanced_assert.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <optional>
#include <utility>

PushFlow::PushFlow(std::shared_ptr<Repository> repo, UserPrompts& prompts, ConsoleLog& log) :
	_repo{ std::move(repo) },
	_prompts{ prompts },
	_log{ log }
{
}

bool PushFlow::running() const
{
	return _repo->pushHeldBy(this);
}

void PushFlow::start(PushMode mode, const QString& upToCommit)
{
	_repo->beginPush(this);
	_log.clearLog();

	_repo->planPush(mode, upToCommit, [this, mode, upToCommit](std::expected<std::vector<PushStep>, QString> steps) {
		if (!steps)
		{
			endPush();
			showError(tr("Cannot push"), steps.error());
			return;
		}

		_pushSteps = std::move(*steps);
		assert_r(!_pushSteps.empty()); // with no step to end it, the push would hold its lock for good
		_stepRuns.assign(_pushSteps.size(), {});
		if (!lockPushedSubmodules() || (mode == PushMode::OneByOne && !confirmOneByOnePush())
			|| (mode == PushMode::UpTo && !confirmPushUpTo(upToCommit)))
		{
			endPush();
			return;
		}
		startReadySteps();
	});
}

bool PushFlow::lockPushedSubmodules()
{
	std::vector<std::shared_ptr<Repository>> submodules;
	for (const RepositoryLocation& location : _repo->submodulesPushedBy(_pushSteps))
	{
		std::shared_ptr<Repository> submodule = sharedRepository(location);
		if (submodule->writeInFlight())
		{
			_prompts.notice(tr("Cannot push"), tr("Submodule '%1' has a write of its own in flight. Wait for it to finish, then push again.")
				.arg(QDir{ _repo->path() }.relativeFilePath(location.root)));
			return false;
		}
		submodules.push_back(std::move(submodule));
	}

	for (const std::shared_ptr<Repository>& submodule : submodules)
		submodule->beginPush(this);
	_pushedSubmodules = std::move(submodules);
	return true;
}

void PushFlow::endPush()
{
	const std::vector<std::shared_ptr<Repository>> submodules = std::exchange(_pushedSubmodules, {});
	for (const std::shared_ptr<Repository>& submodule : submodules)
		submodule->endPush();
	_repo->endPush();
	emit ended();
}

void PushFlow::refreshAfterPush()
{
	_repo->refresh();
}

bool PushFlow::confirmOneByOnePush()
{
	const RepoState& state = _repo->state();
	const auto commitCount = int(std::ranges::count_if(_pushSteps, [](const PushStep& step) { return !step.commit.isEmpty(); }));
	QString text = tr("Push %1 commit(s) to %2 one at a time? Each push can start a CI run.").arg(commitCount).arg(state.upstream);
	if (const int publishedWithMerges = state.ahead - commitCount; publishedWithMerges > 0)
		text += QLatin1Char('\n') + tr("%1 more commit(s) arrive with the merges that bring them in.").arg(publishedWithMerges);
	if (std::ranges::any_of(_pushSteps, [](const PushStep& step) { return !step.subject.isEmpty(); }))
		text += QLatin1Char('\n') + tr("Submodules with unpushed commits are pushed first, with one push each.");

	return _prompts.ask(tr("Push one by one?"), text, { tr("Push one by one") }) == 0;
}

bool PushFlow::confirmPushUpTo(const QString& commit)
{
	QString text = tr("Push %1 and every unpushed commit before it? The commits after it stay unpushed.").arg(shortSha(commit));
	if (!_pushedSubmodules.empty())
		text += QLatin1Char('\n') + tr("Submodules with unpushed commits are pushed first, each with all of its unpushed commits.");

	return _prompts.ask(tr("Push up to here?"), text, { tr("Push") }) == 0;
}

void PushFlow::startReadySteps()
{
	const auto succeeded = [this](size_t index) { return _stepRuns[index].state == StepRun::State::Succeeded; };
	// While a step stands failed, only the retries the user accepted start
	const bool retriesOnly = anyStepFailed();

	bool everyEarlierStepSucceeded = true;
	for (size_t index = 0; index < _pushSteps.size() && _runningSteps < MaxParallelSteps; ++index)
	{
		const std::optional<std::vector<size_t>>& prerequisites = _pushSteps[index].prerequisites;
		// A step waiting for a later one would never start
		assert_r(!prerequisites || std::ranges::all_of(*prerequisites, [index](size_t prerequisite) { return prerequisite < index; }));

		const bool ready = prerequisites ? std::ranges::all_of(*prerequisites, succeeded) : everyEarlierStepSucceeded;
		const StepRun& run = _stepRuns[index];
		if (ready && run.state == StepRun::State::NotStarted && (run.setUpstream || !retriesOnly))
			startStep(index);
		everyEarlierStepSucceeded = everyEarlierStepSucceeded && succeeded(index);
	}
}

bool PushFlow::anyStepFailed() const
{
	return std::ranges::any_of(_stepRuns, [](const StepRun& run) { return run.state == StepRun::State::Failed; });
}

void PushFlow::startStep(size_t index)
{
	StepRun& run = _stepRuns[index];
	run.state = StepRun::State::Running;
	++_runningSteps;

	Vcs::Job* job = _repo->runPushStep(_pushSteps[index], run.setUpstream, [this, index](const ProcessResult& result) { stepEnded(index, result); });
	run.outputEncoding = converterEncoding(job->textEncoding());
	job->streamTo([this, index](const QByteArray& chunk) {
		if (_logOrder.front() == index)
			_log.appendOutput(chunk);
		else
			_stepRuns[index].heldOutput += chunk;
	});

	_logOrder.push_back(index);
	if (_logOrder.size() == 1)
		openLogEntry(index);
}

void PushFlow::stepEnded(size_t index, const ProcessResult& result)
{
	StepRun& run = _stepRuns[index];
	run.state = result.ok ? StepRun::State::Succeeded : StepRun::State::Failed;
	run.result = result;
	--_runningSteps;
	closeEndedLogEntries();

	startReadySteps();
	if (_runningSteps > 0)
		return;

	if (anyStepFailed())
	{
		settleFailedSteps();
		return;
	}
	// Nothing was left to start: every step has succeeded
	endPush();
	refreshAfterPush();
}

void PushFlow::settleFailedSteps()
{
	assert_r(_runningSteps == 0);

	// The failed steps that reported no upstream and were not offered one yet, each with the upstream to offer
	std::vector<std::pair<size_t, QString>> missingUpstreams;
	bool anyOtherFailure = false;
	for (size_t index = 0; index < _stepRuns.size(); ++index)
	{
		const StepRun& run = _stepRuns[index];
		if (run.state != StepRun::State::Failed || run.upstreamDeclined)
			continue;

		std::optional<QString> upstream;
		if (!run.setUpstream) // the retry already carried one
			upstream = _repo->missingUpstreamName(_pushSteps[index], run.result);
		if (upstream)
			missingUpstreams.emplace_back(index, std::move(*upstream));
		else
			anyOtherFailure = true;
	}

	if (!anyOtherFailure)
	{
		// Every offer is answered before a retry starts: a prompt runs an event loop, in which a running step would end
		for (const auto& [index, upstream] : missingUpstreams)
		{
			if (confirmSettingUpstream(index, upstream))
				_stepRuns[index] = { .setUpstream = true };
			else
				_stepRuns[index].upstreamDeclined = true;
		}
		startReadySteps();
		if (_runningSteps > 0)
			return;
	}

	endPush();

	// A one-by-one push may have published some of this repository's commits
	bool ownStepSucceeded = false;
	for (size_t index = 0; index < _stepRuns.size(); ++index)
		ownStepSucceeded = ownStepSucceeded || (_pushSteps[index].subject.isEmpty() && _stepRuns[index].state == StepRun::State::Succeeded);
	if (ownStepSucceeded)
		refreshAfterPush();

	// Not the steps whose offer was declined: the offer already named their failure
	std::vector<size_t> failedSteps;
	for (size_t index = 0; index < _stepRuns.size(); ++index)
	{
		if (_stepRuns[index].state == StepRun::State::Failed && !_stepRuns[index].upstreamDeclined)
			failedSteps.push_back(index);
	}
	if (failedSteps.empty())
		return;

	QStringList details;
	for (const size_t index : failedSteps)
	{
		const StepRun& run = _stepRuns[index];
		// Several failures: each under the command the log shows for it
		details.push_back(failedSteps.size() == 1 ? run.result.errorText()
			: _repo->pushCommandLabel(_pushSteps[index], run.setUpstream) + QLatin1Char('\n') + run.result.errorText());
	}
	showError(tr("Push failed"), details.join(QStringLiteral("\n\n")));
}

bool PushFlow::confirmSettingUpstream(size_t index, const QString& upstream)
{
	const PushStep& step = _pushSteps[index];
	const QString text = step.subject.isEmpty()
		? tr("The branch '%1' has no upstream configured. Push it to '%2' and set the upstream?").arg(step.branch, upstream)
		: tr("Submodule '%1' is on branch '%2', which has no upstream configured. Push it to '%3' and set the upstream?")
			.arg(step.subject, step.branch, upstream);

	return _prompts.ask(tr("No upstream branch"), text, { tr("Push and set upstream") }) == 0;
}

void PushFlow::openLogEntry(size_t index)
{
	StepRun& run = _stepRuns[index];
	emit stepStarting();
	_log.beginEntry(_repo->pushCommandLabel(_pushSteps[index], run.setUpstream));
	_log.setEncoding(run.outputEncoding);
	_log.appendOutput(std::exchange(run.heldOutput, {}));
}

void PushFlow::closeEndedLogEntries()
{
	while (!_logOrder.empty() && _stepRuns[_logOrder.front()].state != StepRun::State::Running)
	{
		appendVerdict(_stepRuns[_logOrder.front()].result);
		_logOrder.pop_front();
		if (!_logOrder.empty())
			openLogEntry(_logOrder.front());
	}
}

void PushFlow::appendVerdict(const ProcessResult& result)
{
	// The output went into the log already; only the verdict is left to add
	if (result.ok)
		_log.appendNote(tr("Succeeded"), ConsoleLog::NoteKind::Success);
	else if (result.outcome == ProcessOutcome::Exited)
		_log.appendNote(tr("Process failed with exit code %1").arg(result.exitCode), ConsoleLog::NoteKind::Failure);
	else // no exit code: never started, or died without exiting
		_log.appendNote(result.errorText(), ConsoleLog::NoteKind::Failure);
}

void PushFlow::showError(const QString& title, const QString& details)
{
	// The command's output verbatim: hook output is what makes a rejected push diagnosable
	_prompts.notice(title, title + QLatin1Char('.'), details);
}
