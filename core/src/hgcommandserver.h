#pragma once

#include "vcsprocess.h"

DISABLE_COMPILER_WARNINGS
#include <QDeadlineTimer>
#include <QSet>
RESTORE_COMPILER_WARNINGS

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class QProcess;
class QTimer;
class HgCommandServer;
class HgServerPool;

namespace Hg {

// One command on a running hg command server, with the same contract as a process job.
// The protocol has no per-command cancel: cancelling suppresses delivery and lets the command finish.
// A cancelled command that overstays a grace period gets its server killed; the pool respawns on demand.
class ServerJob final : public Vcs::Job
{
public:
	// freshRepository: see HgCommandServer::execute
	ServerJob(Vcs::Tool tool, QString workDir, QStringList args, const QObject* context, Vcs::Callback callback, bool freshRepository);

	void cancel() override;

private:
	friend class ::HgCommandServer;
	friend class ::HgServerPool;

	// The protocol events, called by the server running this
	void deliverOutput(const QByteArray& chunk) { collectOutput(chunk); }
	void deliverError(const QByteArray& chunk) { collectError(chunk); }
	void completed(int exitCode);
	// The server died under the command, or never came up; its own stderr or the OS's launch error is the
	// only diagnosis there is
	void failed(ProcessOutcome outcome, const QByteArray& serverStderr, const QString& launchError);

	[[nodiscard]] bool abandonedWhileQueued() const { return _hasContext && !_context; }

private:
	QPointer<HgCommandServer> _runningOn; // set while in flight; a queued or finished job has none
	const bool _freshRepository;
};

} // namespace Hg

// One `hg serve --cmdserver pipe` process: the interpreter, the config and the bound repository load once,
// then each request runs one command over the pipe.
// Framing: 1 channel byte + u32 BE length. 'o'/'e' carry output, 'r' the exit code, 'I'/'L' request input.
// A frame that cannot be one is treated as a desynced stream: the server is killed and the command fails,
// since a length that is really file content would otherwise be waited on forever.
// Input requests are always answered empty: ui.interactive=False means nothing should ask, and an
// unanswered request would deadlock the pipe.
class HgCommandServer final : public QObject
{
public:
	HgCommandServer(const Vcs::Tool& tool, QString bindRoot, HgServerPool& pool);
	~HgCommandServer() override;

	[[nodiscard]] const QString& bindRoot() const { return _bindRoot; }
	[[nodiscard]] const QString& executable() const { return _executable; }
	[[nodiscard]] bool helloSeen() const { return _helloSeen; }
	[[nodiscard]] bool retiring() const { return _retiring; }
	[[nodiscard]] bool idle() const { return _helloSeen && !_dead && !_dying && !_retiring && !_currentJob; }
	[[nodiscard]] Hg::ServerJob* currentJob() const { return _currentJob; }
	[[nodiscard]] const QByteArray& ownStderr() const { return _ownStderr; }

	// The server must be idle.
	// hg reuses the bound repository only for a command carrying neither -R nor --cwd, so one for another
	// repository builds and closes a repository object of its own: it pays that, and reads the changelog and
	// dirstate cold, but no interpreter start. Only the bound repository keeps its caches between commands.
	// A job asking for a fresh repository gets one the same way, even for the bound root: the bound repository
	// rereads .hgignore only after .hg/dirstate changes on disk (hg.md).
	void execute(Hg::ServerJob* job);

	// Shutdown, in this order: stop taking part in the pool and let the command in flight run to its end,
	// then wait for the exit until `deadline`. Anything still running when the server is destroyed is killed.
	void requestExit();
	void waitForExit(QDeadlineTimer deadline);

	// Takes no further jobs and exits once the command in flight, if any, has delivered its result.
	// The pool drops it on that exit without latching a failure.
	void retire();

	// Fails the current command; the pool respawns on demand
	void killServer();

	// The pool's notices that no open repository contains the bound root any more, or that one does again
	void bindRootClosed();
	void bindRootOpened();

	// Blocks until the server has sent output, and handles it: this may run the callback of the job in flight.
	// False once the deadline passes or the process has ended.
	[[nodiscard]] bool waitForOutput(QDeadlineTimer deadline);

private:
	void consumeChunks();
	void handleChunk(char channel, const QByteArray& payload);
	void readHello(const QByteArray& payload);
	void died(); // fails the current command, tells the pool

private:
	HgServerPool& _pool;
	const QString _bindRoot;
	const QString _executable;
	QProcess* _process = nullptr;
	// Retires the server when it fires, see the pool's class comment
	QTimer* _retireTimer = nullptr;
	QByteArray _buffer;    // stdout bytes not yet consumed as chunks
	QByteArray _ownStderr; // the server's own stderr (extension warnings, crash text), never a command's output
	Hg::ServerJob* _currentJob = nullptr;
	bool _helloSeen = false;
	bool _dying = false; // killServer() ran; the finished signal has not arrived yet
	bool _retiring = false;
	bool _dead = false;
};

// Up to MaxServers servers, spawned on demand, each bound to the repository of the job waiting at the time.
// Jobs queue FIFO; a free server prefers a job for its own repository.
// A server dying before its hello latches its cause: a launch failure (hg missing) routes everything
// through plain processes, a pre-hello crash (broken repo config) routes only that repository's jobs there.
// runOpeningLookup() resets the latches that apply to it: opening a repository is a new attempt.
// A settings change resets both latches and retires servers running another executable: the executable path is a setting.
// A server retires on its own, since it keeps its bound root in use (the cwd, which Windows will not delete or rename):
//   bound inside an open repository - after IdleRetireMs without a command
//   otherwise - ClosedRetireMs after the last repository containing it closed, commands or not
class HgServerPool final
{
public:
	static HgServerPool& instance();

	// The same contract as Vcs::run. Commands with stdin data go to the process transport, since the server's
	// input channels are answered empty (no hg call site sends any).
	// freshRepository: see HgCommandServer::execute
	Vcs::Job* run(const Vcs::Tool& tool, const QString& workDir, QStringList args, const QObject* context,
		Vcs::Callback callback, QByteArray stdinData, bool freshRepository);

	// Runs the read-only command that looks up the repository at `root` before it opens, and blocks until it is done.
	// Starts all the servers, bound to `root`, where none exists: the first refresh follows at once and needs them all.
	// Empty where no server answered: hg does not start or does not serve this repository, every server is busy, or the deadline passed.
	[[nodiscard]] std::optional<ProcessResult> runOpeningLookup(const Vcs::Tool& tool, const QString& root, QStringList args,
		QDeadlineTimer deadline);

	// Ends every server, letting the command in flight on each finish; what overstays the shared budget is
	// killed. Queued commands are dropped undelivered. Only called once no event loop runs any more.
	void shutdown();

	// Counted per root: several windows hold a repository object each for the same one
	void repositoryOpened(const QString& root);
	void repositoryClosed(const QString& root);

private:
	friend class HgCommandServer;
	friend class Hg::ServerJob;

	HgServerPool(); // installs the settings hook, see the class comment

	void dispatch();
	// Prefers a server bound to `workDir`. Null where every server is busy or starting.
	[[nodiscard]] HgCommandServer* idleServer(const QString& workDir) const;
	// Starts servers bound to `bindRoot` until there are `count`
	void startServers(const Vcs::Tool& tool, const QString& bindRoot, size_t count);
	void removeQueued(Hg::ServerJob* job);
	void serverReady(HgCommandServer* server);
	void serverFreed(HgCommandServer* server);
	void serverDied(HgCommandServer* server, ProcessOutcome outcome, const QString& launchError);

	[[nodiscard]] bool insideOpenRepository(const QString& path) const;

private:
	static constexpr int MaxServers = 4;

	std::vector<std::unique_ptr<HgCommandServer>> _servers;
	std::map<QString, int> _openRepositoryCounts;
	std::deque<Hg::ServerJob*> _queue;
	// hg itself cannot launch: everything goes through plain processes until this is reset, see the class comment
	bool _unavailable = false;
	// Repositories whose server died before its hello (broken repo hgrc or extension): their jobs bypass the
	// pool, so each command fails with hg's own error for that repository instead of poisoning the shared
	// queue. A repository fixed outside the app stays here until it is opened again or the settings change.
	QSet<QString> _failedRoots;
	bool _shutDown = false; // for the assert in run(): a command started after shutdown() would spawn a server again
};
