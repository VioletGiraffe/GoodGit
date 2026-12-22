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
		if (!lockPushedSubmodules() || (mode == PushMode::OneByOne && !confirmOneByOnePush())
			|| (mode == PushMode::UpTo && !confirmPushUpTo(upToCommit)))
		{
			endPush();
			return;
		}
		runPushStep(0, /*setUpstream=*/false);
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

void PushFlow::runPushStep(size_t index, bool setUpstream)
{
	assert_r(index < _pushSteps.size());
	const PushStep& step = _pushSteps[index];

	emit stepStarting();
	_log.beginEntry(_repo->pushCommandLabel(step, setUpstream));

	const auto onDone = [this, index, setUpstream](const ProcessResult& result) {
		closePushLogEntry(result);

		if (result.ok)
		{
			if (index + 1 < _pushSteps.size())
			{
				runPushStep(index + 1, /*setUpstream=*/false);
				return;
			}
			endPush();
			refreshAfterPush();
			return;
		}

		std::optional<QString> missingUpstream;
		if (!setUpstream) // the retry already carried one
			missingUpstream = _repo->missingUpstreamName(_pushSteps[index], result);

		if (missingUpstream && offerUpstreamThenRetry(index, *missingUpstream))
			return;

		endPush();
		if (index > 0 && _pushSteps[index - 1].subject.isEmpty()) // a one-by-one push published some of this repository's commits
			refreshAfterPush();
		if (!missingUpstream) // a declined offer already named this failure
			showError(tr("Push failed"), result.errorText());
	};

	Vcs::Job* job = _repo->runPushStep(step, setUpstream, onDone);
	_log.setEncoding(converterEncoding(job->textEncoding()));
	job->streamTo([this](const QByteArray& chunk) { _log.appendOutput(chunk); });
}

bool PushFlow::offerUpstreamThenRetry(size_t index, const QString& upstream)
{
	const PushStep& step = _pushSteps[index];
	const QString text = step.subject.isEmpty()
		? tr("The branch '%1' has no upstream configured. Push it to '%2' and set the upstream?").arg(step.branch, upstream)
		: tr("Submodule '%1' is on branch '%2', which has no upstream configured. Push it to '%3' and set the upstream?")
			.arg(step.subject, step.branch, upstream);

	if (_prompts.ask(tr("No upstream branch"), text, { tr("Push and set upstream") }) != 0)
		return false;

	runPushStep(index, /*setUpstream=*/true);
	return true;
}

void PushFlow::closePushLogEntry(const ProcessResult& result)
{
	// The output was streamed into the log as it ran; only the verdict is left to add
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
