#include "hgcommandserver.h"
#include "hgprocess.h"

#include "assert/advanced_assert.h"
#include "appdialogs/csettingsnotifier.h"
#include "fs.hpp" // thin_io
#include "qt_paths.hpp" // thin_io

DISABLE_COMPILER_WARNINGS
#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QTimer>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <utility>

namespace {

constexpr int CancelGraceMs = 2000;
constexpr int IdleRetireMs = 5 * 60 * 1000;
// Short: closing a window is often followed by deleting or moving the folder, but a reopen soon after still finds the server warm
constexpr int ClosedRetireMs = 5000;
// The whole pool's budget for exiting at shutdown, not each server's: long enough for a commit in flight to finish
constexpr int ShutdownWaitMs = 5000;
// No hg command sends a frame this large; a length read out of a desynced stream almost always exceeds it
constexpr quint32 MaxFrameBytes = 1u << 30;

// The protocol's channels are single letters; anything else means the stream is off its frame boundary
bool isProtocolChannel(char channel)
{
	return (channel >= 'a' && channel <= 'z') || (channel >= 'A' && channel <= 'Z');
}

void appendBigEndianU32(QByteArray& buffer, quint32 value)
{
	const quint32 bigEndian = qToBigEndian(value);
	buffer.append(reinterpret_cast<const char*>(&bigEndian), 4);
}

// Paths compare as spelled: a server's bound root is a job's working directory, built from its repository's root
bool isInsideRoot(const QString& path, const QString& root)
{
	return path.startsWith(root) && (path.size() == root.size() || path.at(root.size()) == QLatin1Char('/'));
}

// Follows links: a user's file may be a link into a folder of such files
Hg::ConfigurationTimes::WriteTimes writeTimes(const QStringList& files)
{
	Hg::ConfigurationTimes::WriteTimes times;
	for (const QString& file : files)
	{
		const auto nativePath = thin_io::native_path(file);
		const auto status = thin_io::get_entry_status(nativePath.data(), thin_io::link_behavior::follow);
		times.push_back(status ? std::optional{ status->times.last_write } : std::nullopt);
	}
	return times;
}

// The configuration files hg names in `hg help config.files`, those a user edits.
// Not covered, so an edit there is seen only by servers started later:
//   the system's and the installation's files
//   a file that another one includes
//   the files of a share's source repository
//   HGRCPATH naming a directory, whose *.rc files hg reads, or a path with a variable in it
Hg::ConfigurationTimes::WriteTimes userConfigurationTimes()
{
	if (qEnvironmentVariableIsSet("HGRCPATH")) // hg then reads these instead
		return writeTimes(qEnvironmentVariable("HGRCPATH").split(QDir::listSeparator(), Qt::SkipEmptyParts));

	QStringList files;
#ifdef Q_OS_WIN
	for (const char* const variable : { "HOME", "USERPROFILE" })
	{
		if (const QString home = qEnvironmentVariable(variable); !home.isEmpty())
			files << home + QStringLiteral("/mercurial.ini") << home + QStringLiteral("/.hgrc");
	}
#else
	const QString home = qEnvironmentVariable("HOME"), configHome = qEnvironmentVariable("XDG_CONFIG_HOME");
	files << home + QStringLiteral("/.hgrc")
		<< (QDir::isAbsolutePath(configHome) ? configHome : home + QStringLiteral("/.config")) + QStringLiteral("/hg/hgrc");
#endif
	return writeTimes(files);
}

Hg::ConfigurationTimes::WriteTimes repositoryConfigurationTimes(const QString& root)
{
	return writeTimes({ root + QStringLiteral("/.hg/hgrc"), root + QStringLiteral("/.hg/hgrc-not-shared") });
}

} // namespace

namespace Hg {

ServerJob::ServerJob(Vcs::Tool tool, QString workDir, QStringList args, const QObject* context, Vcs::Callback callback, bool freshRepository) :
	Vcs::Job{ std::move(tool), std::move(workDir), std::move(args), {}, context, std::move(callback) },
	_freshRepository{ freshRepository }
{
}

void ServerJob::completed(int exitCode)
{
	_runningOn = nullptr;
	ProcessResult result;
	result.out = std::move(_out);
	result.err = std::move(_err);
	result.outcome = ProcessOutcome::Exited;
	result.exitCode = exitCode;
	result.ok = exitCode == 0;
	finish(std::move(result));
}

void ServerJob::failed(ProcessOutcome outcome, const QByteArray& serverStderr, const QString& launchError)
{
	_runningOn = nullptr;
	ProcessResult result;
	result.out = std::move(_out);
	result.err = _err + serverStderr;
	result.outcome = outcome;
	result.launchError = launchError;
	finish(std::move(result));
}

void ServerJob::cancel()
{
	_cancelled = true;
	if (!_runningOn)
	{
		HgServerPool::instance().removeQueued(this);
		deleteLater();
		return;
	}

	// Delivery is already suppressed; the command gets a grace period, since killing costs a warm server and
	// most commands finish in tens of milliseconds anyway
	QTimer::singleShot(CancelGraceMs, _runningOn, [server = _runningOn, self = QPointer<ServerJob>{ this }] {
		if (self && server->currentJob() == self)
			server->killServer();
	});
}

} // namespace Hg

HgCommandServer::HgCommandServer(const Vcs::Tool& tool, QString bindRoot, HgServerPool& pool) :
	_pool{ pool },
	_bindRoot{ std::move(bindRoot) },
	_executable{ tool.executable },
	_configurationTimes{ .userFiles = userConfigurationTimes(), .repositoryFiles = repositoryConfigurationTimes(_bindRoot) }
{
	_process = new QProcess(this);
	Vcs::applyControllingTerminalSetting(*_process);
#ifdef Q_OS_WIN
	// A hidden console, shared by the processes the server starts. Qt requests one only where this process has no console:
	// under a terminal front end the server and its ssh would share the terminal the user types into.
	_process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
		constexpr unsigned long CreateNoWindow = 0x08000000;
		args->flags |= CreateNoWindow;
	});
#endif
	_process->setWorkingDirectory(_bindRoot);
	_process->setProcessEnvironment(tool.environment);

	_retireTimer = new QTimer(this);
	_retireTimer->setSingleShot(true);
	connect(_retireTimer, &QTimer::timeout, this, &HgCommandServer::retire);

	connect(_process, &QProcess::readyReadStandardOutput, this, [this] {
		_buffer += _process->readAllStandardOutput();
		consumeChunks();
	});
	connect(_process, &QProcess::readyReadStandardError, this, [this] {
		_ownStderr += _process->readAllStandardError();
	});
	connect(_process, &QProcess::finished, this, [this] { died(); });
	// Queued: start() emits this synchronously when the OS refuses the launch, and failing the queue fires job
	// callbacks, which must come from the event loop
	connect(_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
		if (error == QProcess::FailedToStart)
			died(); // crashes arrive via finished()
	}, Qt::QueuedConnection);

	_process->start(tool.executable, { QStringLiteral("serve"), QStringLiteral("--cmdserver"), QStringLiteral("pipe"),
		QStringLiteral("-R"), _bindRoot });
}

HgCommandServer::~HgCommandServer()
{
	_dead = true; // waitForFinished emits finished; died() must not run mid-destruction
	if (_process->state() != QProcess::NotRunning)
	{
		_process->kill();
		_process->waitForFinished(Vcs::KillWaitMs);
	}
}

void HgCommandServer::requestExit()
{
	// died() erases this server from the list shutdown() is walking, and delivers a result nobody is left to take
	_dead = true;
	_process->closeWriteChannel(); // the command server exits at stdin EOF, once the command in flight is done
}

void HgCommandServer::waitForExit(QDeadlineTimer deadline)
{
	_process->waitForFinished(int(deadline.remainingTime()));
}

void HgCommandServer::retire()
{
	_retiring = true;
	// The command server exits at stdin EOF, after the command in flight: its output is still read and delivered
	_process->closeWriteChannel();
}

void HgCommandServer::execute(Hg::ServerJob* job)
{
	assert_r(idle());
	_currentJob = job;
	job->_runningOn = this;
	if (_pool.insideOpenRepository(_bindRoot))
		_retireTimer->stop(); // a closed root's deadline keeps running

	QStringList args = job->_args;
	// Without -R the command runs on the bound repository whatever the cwd; without --cwd relative paths
	// resolve against the server's cwd
	if (job->_workDir != _bindRoot || job->_freshRepository)
		args = QStringList{ QStringLiteral("-R"), job->_workDir, QStringLiteral("--cwd"), job->_workDir } + args;

	// The same bytes hg would read from a real command line
	QByteArray block;
	for (const QString& arg : args)
	{
		if (!block.isEmpty())
			block += '\0';
		block += Hg::localBytes(arg);
	}

	QByteArray message = QByteArrayLiteral("runcommand\n");
	appendBigEndianU32(message, quint32(block.size()));
	message += block;
	_process->write(message);
}

void HgCommandServer::killServer()
{
	_dying = true; // idle() must refuse new jobs until died() runs
	_buffer.clear(); // consumeChunks may still be in its loop
	_process->kill(); // died() runs from the finished signal
}

void HgCommandServer::bindRootClosed()
{
	_retireTimer->start(ClosedRetireMs);
}

void HgCommandServer::bindRootOpened()
{
	if (_currentJob)
		_retireTimer->stop();
	else
		_retireTimer->start(IdleRetireMs);
}

bool HgCommandServer::waitForOutput(QDeadlineTimer deadline)
{
	return _process->waitForReadyRead(int(deadline.remainingTime()));
}

void HgCommandServer::consumeChunks()
{
	while (!_dead)
	{
		if (_buffer.size() < 5)
			return;
		const char channel = _buffer.at(0);
		const quint32 length = qFromBigEndian<quint32>(_buffer.constData() + 1);

		// The last point a desync is catchable: past it a garbage length is waited on forever, on a server that
		// stays alive and so never reports anything. A first byte that is not a letter fails the channel test;
		// text whose first byte is a letter reads as a length above the cap.
		if (!isProtocolChannel(channel) || length > MaxFrameBytes)
		{
			// Carried into the command's failure, which has no other diagnosis
			_ownStderr += "The command server's output framing desynced, so the command was stopped. An extension "
				"or hook writing to stdout is the usual cause.\n";
			killServer();
			return;
		}

		// An input request's length is how much input is wanted; no payload follows. Always answered empty,
		// see the class comment.
		if (channel == 'I' || channel == 'L')
		{
			_buffer.remove(0, 5);
			QByteArray empty;
			appendBigEndianU32(empty, 0);
			_process->write(empty);
			continue;
		}

		if (_buffer.size() - 5 < qsizetype(length))
			return;
		const QByteArray payload = _buffer.mid(5, qsizetype(length));
		_buffer.remove(0, 5 + qsizetype(length));
		handleChunk(channel, payload);
	}
}

void HgCommandServer::handleChunk(char channel, const QByteArray& payload)
{
	switch (channel)
	{
	case 'o':
		if (!_helloSeen)
			readHello(payload);
		else if (_currentJob)
			_currentJob->deliverOutput(payload);
		return;
	case 'e':
		if (_currentJob)
			_currentJob->deliverError(payload);
		return;
	case 'r':
		if (!_currentJob || payload.size() != 4)
		{
			killServer(); // a result outside a command, or malformed; died() fails the command if one runs
			return;
		}
		// Before the job's callback, which runs synchronously and may start the next command on this server
		if (_pool.insideOpenRepository(_bindRoot))
			_retireTimer->start(IdleRetireMs);
		std::exchange(_currentJob, nullptr)->completed(qFromBigEndian<qint32>(payload.constData()));
		_pool.serverFreed(this);
		return;
	default:
		// A lowercase channel is optional and skippable; an uppercase one is required, so an unknown one
		// means a server this end cannot use
		if (channel >= 'A' && channel <= 'Z')
			killServer();
		return;
	}
}

void HgCommandServer::readHello(const QByteArray& payload)
{
	// "capabilities: ... runcommand ...\nencoding: ..."; runcommand is the only capability used
	if (!payload.contains("runcommand"))
	{
		killServer();
		return;
	}
	_helloSeen = true;
	_retireTimer->start(_pool.insideOpenRepository(_bindRoot) ? IdleRetireMs : ClosedRetireMs);
	_pool.serverReady(this);
}

void HgCommandServer::died()
{
	if (_dead)
		return;
	_dead = true;

	const bool launchFailed = _process->error() == QProcess::FailedToStart;
	const ProcessOutcome outcome = launchFailed ? ProcessOutcome::LaunchFailed : ProcessOutcome::Crashed;
	const QString launchError = launchFailed ? _process->errorString() : QString{};
	if (Hg::ServerJob* job = std::exchange(_currentJob, nullptr))
		job->failed(outcome, _ownStderr, launchError);
	_pool.serverDied(this, outcome, launchError);
}

HgServerPool& HgServerPool::instance()
{
	static HgServerPool pool;
	return pool;
}

HgServerPool::HgServerPool()
{
	// The executable path is a setting, so a settings change may have fixed what the latches remember.
	// Servers keep the executable they started with; dispatch() spawns with a queued job's tool.
	QObject::connect(&CSettingsNotifier::instance(), &CSettingsNotifier::settingsChanged, QCoreApplication::instance(), [this] {
		_unavailable = false;
		_failedRoots.clear();

		const QString executable = Hg::executablePath();
		for (Hg::ServerJob* job : _queue)
			job->_tool.executable = executable;
		for (const auto& server : _servers)
		{
			if (server->executable() != executable)
				server->retire();
		}
	});
}

void HgServerPool::shutdown()
{
	for (Hg::ServerJob* job : _queue)
		delete job; // never started, and there is no event loop left for deleteLater
	_queue.clear();

	for (const auto& server : _servers)
		server->requestExit();

	const QDeadlineTimer deadline{ ShutdownWaitMs };
	for (const auto& server : _servers)
		server->waitForExit(deadline);

	_servers.clear(); // the destructor kills whatever did not exit in time
	_shutDown = true;
}

void HgServerPool::repositoryOpened(const QString& root)
{
	if (_openRepositoryCounts[root]++ > 0)
		return;

	for (const auto& server : _servers)
	{
		if (isInsideRoot(server->bindRoot(), root))
			server->bindRootOpened();
	}
}

void HgServerPool::repositoryClosed(const QString& root)
{
	const auto open = _openRepositoryCounts.find(root);
	assert_and_return_r(open != _openRepositoryCounts.end(), );
	if (--open->second > 0)
		return;
	_openRepositoryCounts.erase(open);

	for (const auto& server : _servers)
	{
		if (isInsideRoot(server->bindRoot(), root) && !insideOpenRepository(server->bindRoot()))
			server->bindRootClosed();
	}
}

bool HgServerPool::insideOpenRepository(const QString& path) const
{
	return std::ranges::any_of(_openRepositoryCounts, [&path](const auto& open) { return isInsideRoot(path, open.first); });
}

Vcs::Job* HgServerPool::run(const Vcs::Tool& tool, const QString& workDir, QStringList args, const QObject* context,
	Vcs::Callback callback, QByteArray stdinData, bool freshRepository)
{
	assert_r(!_shutDown);
	dropWhatOldConfigurationCaused(workDir);
	if (_unavailable || _failedRoots.contains(workDir) || !stdinData.isEmpty())
		return Vcs::run(tool, workDir, std::move(args), context, std::move(callback), std::move(stdinData));

	auto* job = new Hg::ServerJob{ tool, workDir, std::move(args), context, std::move(callback), freshRepository };
	_queue.push_back(job);
	dispatch();
	return job;
}

std::optional<ProcessResult> HgServerPool::runOpeningLookup(const Vcs::Tool& tool, const QString& root, QStringList args, QDeadlineTimer deadline)
{
	assert_r(!_shutDown);
	_unavailable = false;
	_failedRoots.erase(root);
	dropWhatOldConfigurationCaused(root);

	// Only an idle server or one started here. Waiting on a server delivers the result of the command it runs, so waiting on a
	// busy one would run another view's callback inside this call, which that view does not expect outside the event loop.
	HgCommandServer* server = idleServer(root);
	if (!server)
	{
		if (!_servers.empty())
			return {};

		assert_r(_queue.empty()); // a queued job keeps at least one server
		startServers(tool, root, MaxServers);
		server = _servers.front().get();
		// The pool lets go of a server that dies here, but the object lives until the event loop runs
		while (!server->helloSeen() && server->waitForOutput(deadline))
			;
		if (!server->idle())
		{
			// The others will not come up either, but their exits arrive only in the event loop. By then the repository may be
			// fixed and opened again, and an exit before the hello would fail its commands. A retired server's exit does not.
			for (const auto& started : _servers)
				started->retire();
			return {};
		}
	}

	std::optional<ProcessResult> result;
	auto* job = new Hg::ServerJob{ tool, root, std::move(args), nullptr, [&result](const ProcessResult& r) { result = r; }, /*freshRepository=*/false };
	server->execute(job);
	while (!result && server->waitForOutput(deadline))
		;
	if (!result)
		job->cancel(); // the callback must not run once `result` is gone
	else if (result->outcome != ProcessOutcome::Exited)
		result.reset();
	return result;
}

HgCommandServer* HgServerPool::idleServer(const QString& workDir) const
{
	HgCommandServer* idle = nullptr;
	for (const auto& server : _servers)
	{
		if (!server->idle())
			continue;
		if (server->bindRoot() == workDir)
			return server.get();
		if (!idle)
			idle = server.get();
	}
	return idle;
}

void HgServerPool::startServers(const Vcs::Tool& tool, const QString& bindRoot, size_t count)
{
	while (_servers.size() < count)
		_servers.push_back(std::make_unique<HgCommandServer>(tool, bindRoot, *this));
}

void HgServerPool::dropWhatOldConfigurationCaused(const QString& workDir)
{
	if (_rootsSeenThisPass.contains(workDir))
		return;

	if (_rootsSeenThisPass.empty()) // the first command of this pass
	{
		QMetaObject::invokeMethod(QCoreApplication::instance(), [this] { _rootsSeenThisPass.clear(); }, Qt::QueuedConnection);

		const auto current = userConfigurationTimes();
		for (const auto& server : _servers)
		{
			if (server->configurationTimes().userFiles != current)
				server->retire();
		}
		std::erase_if(_failedRoots, [&current](const auto& failed) { return failed.second.userFiles != current; });
	}
	_rootsSeenThisPass.insert(workDir);

	const auto failed = _failedRoots.find(workDir);
	const auto isBoundHere = [&workDir](const auto& server) { return server->bindRoot() == workDir; };
	if (failed == _failedRoots.end() && std::ranges::none_of(_servers, isBoundHere))
		return; // a server bound elsewhere reads this repository's files for each command (hg.md)

	const auto current = repositoryConfigurationTimes(workDir);
	for (const auto& server : _servers)
	{
		if (isBoundHere(server) && server->configurationTimes().repositoryFiles != current)
			server->retire();
	}
	if (failed != _failedRoots.end() && failed->second.repositoryFiles != current)
		_failedRoots.erase(failed);
}

void HgServerPool::dispatch()
{
	while (!_queue.empty())
	{
		Hg::ServerJob* job = _queue.front();
		if (job->abandonedWhileQueued())
		{
			_queue.pop_front();
			job->deleteLater(); // nobody left to deliver to
			continue;
		}

		HgCommandServer* const server = idleServer(job->_workDir);
		if (!server)
		{
			// Nothing idle: spawn a server per waiting job, up to the cap.
			// All bind to the front job's repository: on a fresh pool that is the one whose refresh caused the
			// burst, so the warm caches land where most commands go.
			startServers(job->_tool, job->_workDir, std::min<size_t>(MaxServers, _servers.size() + _queue.size()));
			return;
		}

		_queue.pop_front();
		server->execute(job);
	}
}

void HgServerPool::removeQueued(Hg::ServerJob* job)
{
	std::erase(_queue, job);
}

void HgServerPool::serverReady(HgCommandServer* /*server*/)
{
	dispatch();
}

void HgServerPool::serverFreed(HgCommandServer* /*server*/)
{
	dispatch();
}

void HgServerPool::serverDied(HgCommandServer* server, ProcessOutcome outcome, const QString& launchError)
{
	const QByteArray serverStderr = server->ownStderr();
	const QString deadRoot = server->bindRoot();
	const bool cameUp = server->helloSeen();
	const bool retired = server->retiring();

	// Called from the server's own signal handler, so it is deleted from the event loop
	const auto owned = std::ranges::find_if(_servers, [server](const std::unique_ptr<HgCommandServer>& s) { return s.get() == server; });
	if (owned != _servers.end())
	{
		owned->release()->deleteLater();
		_servers.erase(owned);
	}

	if (cameUp || retired)
	{
		// A crash under a command already failed that command with its own diagnosis.
		// A retired server's exit diagnoses neither the executable nor the repository.
		dispatch(); // respawns on demand if the queue calls for it
		return;
	}

	// The server never came up, and the death names its cause:
	//   launch failure - the executable's, so no root will fare better
	//   crash before the hello - the bound repository's (broken repo hgrc or extension)
	// Only the jobs the cause diagnoses are failed with this server's stderr; the rest stay queued, and
	// dispatch() respawns for them bound to their own front job's repository.
	if (outcome == ProcessOutcome::LaunchFailed)
		_unavailable = true;
	else
		_failedRoots.insert_or_assign(deadRoot, server->configurationTimes());

	std::deque<Hg::ServerJob*> stranded;
	for (auto it = _queue.begin(); it != _queue.end(); )
	{
		if (_unavailable || (*it)->_workDir == deadRoot)
		{
			stranded.push_back(*it);
			it = _queue.erase(it);
		}
		else
			++it;
	}
	for (Hg::ServerJob* job : stranded)
		job->failed(outcome, serverStderr, launchError);
	dispatch();
}
