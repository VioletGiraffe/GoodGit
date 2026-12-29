#pragma once

#include "vcsprocess.h"

#include <expected>

#include <stdint.h>

// Every hg invocation goes through here. The job contract is Vcs::Job's, whichever transport carries it.
// Invariants applied to every call:
//   HGPLAIN=1
//   HGPLAINEXCEPT=progress: a meter still needs progress.assume-tty, which only the push passes
//   --config ui.interactive=False: a prompt nobody would see fails instead of hanging
//   --config diff.nobinary=True: no diff carries a binary file's contents
// The user's extensions stay enabled, like their hooks. A broken extension prints to stderr when the
// interpreter loads, which the app shows verbatim when something else fails.
namespace Hg {

// Server is the default: a warm command server skips the interpreter startup every fresh process pays.
// ServerFreshRepository: a server, with a repository object built for this one command. Required by every command whose
// result depends on the ignore files: a server's cached repository keeps stale ignore rules (hg.md).
// Process is for a command that must own one: a push runs for minutes over the network, and neither its
// duration nor its failures may reach the shared servers.
enum class Transport : uint8_t { Server, ServerFreshRepository, Process };

Vcs::Job* run(const QString& workDir, QStringList args, const QObject* context, Vcs::Callback callback,
	QByteArray stdinData = {}, Transport transport = Transport::Server);

// The root of the repository containing `startPath`, as hg spells it but with forward slashes; or the result that says why there is none.
// Blocks the caller for at most about 10 s; no callback of another command runs meanwhile.
// Queried on a command server, all of which it starts where none runs: the repository opened next then finds them started.
// In a process of its own where startPath is in no repository, or no server answers.
[[nodiscard]] std::expected<QString, ProcessResult> findRoot(const QString& startPath);

// Ends the command servers; each finishes the command in flight first. Called once, on every way out of the
// program, after the event loop: nothing that could start a command is left by then.
void shutdown();

// Paired, one each per repository object: the command servers bound inside a root retire soon after its last one closes
void repositoryOpened(const QString& root);
void repositoryClosed(const QString& root);

// The configured executable, or the default. For the one command started detached rather than through
// run(), which alone applies the environment.
[[nodiscard]] QString executablePath();

// For the one command started detached rather than through run()
[[nodiscard]] QStringList invariantArgs();

// The bytes hg reads for `text`: local 8-bit, with a lone surrogate U+DC80..DCFF becoming its original
// byte - the inverse of hg's utf8b encoding of undecodable path bytes (see jsonRecords in hgparsers.cpp).
// Every byte handed to hg goes through this: argv, listfile and logfile contents, ignore patterns.
[[nodiscard]] QByteArray localBytes(const QString& text);

} // namespace Hg
