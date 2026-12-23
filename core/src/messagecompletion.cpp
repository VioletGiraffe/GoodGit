#include "messagecompletion.h"

#include "hash/wheathash.hpp"

DISABLE_COMPILER_WARNINGS
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <iterator>
#include <utility>

namespace {

// Not Qt's word boundaries: those break on '-' and '/', and a repo-relative path contains both
bool isCompletionTokenChar(QChar c)
{
	return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-') || c == QLatin1Char('.')
		|| c == QLatin1Char('/');
}

bool looksLikeHexSha(const QString& token)
{
	if (token.length() < 7)
		return false;
	for (const QChar c : token)
	{
		if (!c.isDigit() && !(c >= QLatin1Char('a') && c <= QLatin1Char('f')) && !(c >= QLatin1Char('A') && c <= QLatin1Char('F')))
			return false;
	}
	return true;
}

// Letters, not characters: "x1234567" and "a_2_bc" are not words
bool hasEnoughLetters(const QString& token, int minLetters)
{
	int letters = 0;
	for (const QChar c : token)
	{
		if (c.isLetter() && ++letters == minLetters)
			return true;
	}
	return false;
}

// Every changed path in every spelling, plus identifier-shaped words from the diff.
// Context lines count as much as changed ones: the backends ask for the enclosing function, whose names
// describe the change.
// A small stoplist weeds out prose function words.
// Fewer than `minLetters` letters is not worth pooling: typing that much already spells the word out.
// Hex-sha-shaped tokens are dropped: submodule pointer diffs would pollute the pool.
QStringList completionWordsFor(const QStringList& changedPaths, QByteArray diff, int minLetters)
{
	constexpr qsizetype MaxDiffBytesForWords = 8 * 1024 * 1024;
	constexpr qsizetype MaxWords = 20000;
	static const QSet<QString> stopWords = {
		QStringLiteral("with"), QStringLiteral("from"), QStringLiteral("this"), QStringLiteral("that"),
		QStringLiteral("when"), QStringLiteral("then"), QStringLiteral("than"), QStringLiteral("they"),
		QStringLiteral("them"), QStringLiteral("their"), QStringLiteral("there"), QStringLiteral("these"),
		QStringLiteral("those"), QStringLiteral("have"), QStringLiteral("been"), QStringLiteral("being"),
		QStringLiteral("will"), QStringLiteral("would"), QStringLiteral("should"), QStringLiteral("could"),
		QStringLiteral("into"), QStringLiteral("onto"), QStringLiteral("only"), QStringLiteral("over"),
		QStringLiteral("also"), QStringLiteral("each"), QStringLiteral("some"), QStringLiteral("such"),
		QStringLiteral("must"), QStringLiteral("does"), QStringLiteral("done"), QStringLiteral("upon"),
		QStringLiteral("very"), QStringLiteral("more"), QStringLiteral("most"), QStringLiteral("here"),
		QStringLiteral("where"), QStringLiteral("which"), QStringLiteral("while"), QStringLiteral("after"),
		QStringLiteral("before"), QStringLiteral("about"), QStringLiteral("because"),
	};
	// Length is the cheap half of the test: a word of minLetters letters is at least that many characters
	const QRegularExpression wordRe{ QStringLiteral("[A-Za-z_][A-Za-z0-9_]{%1,}").arg(minLetters - 1) };

	QSet<QString> words;
	for (const QString& path : changedPaths)
	{
		// Every spelling goes in - the whole path, each directory prefix, each component: the typed prefix picks
		words.insert(path);
		qsizetype componentStart = 0;
		for (qsizetype slash = path.indexOf(QLatin1Char('/')); slash != -1; slash = path.indexOf(QLatin1Char('/'), componentStart))
		{
			words.insert(path.left(slash + 1));
			words.insert(path.mid(componentStart, slash - componentStart));
			componentStart = slash + 1;
		}
		words.insert(path.mid(componentStart)); // the basename
	}

	diff.truncate(MaxDiffBytesForWords);
	for (const QByteArray& rawLine : diff.split('\n'))
	{
		if (words.size() >= MaxWords)
			break;
		// A hunk header's tail is the enclosing function's name; the numbers before it cannot start a word.
		// Every --git metadata line starts with a letter, so the prefix test alone keeps them out.
		// The space is what tells a file header from a changed line whose own text starts with "--" or "++"
		if (rawLine.size() < 2 || (rawLine[0] != ' ' && rawLine[0] != '+' && rawLine[0] != '-' && rawLine[0] != '@')
			|| rawLine.startsWith("+++ ") || rawLine.startsWith("--- "))
			continue;

		const QString line = QString::fromUtf8(rawLine);
		for (auto it = wordRe.globalMatch(line); it.hasNext(); )
		{
			const QString token = it.next().captured();
			if (hasEnoughLetters(token, minLetters) && !stopWords.contains(token.toLower()) && !looksLikeHexSha(token))
				words.insert(token);
		}
	}
	return QStringList{ words.begin(), words.end() };
}

} // namespace

void MessageCompletion::readSettings()
{
	const QSettings settings;
	_autoPopup = settings.value(Settings::CompletionAutoPopupKey, Settings::CompletionAutoPopupDefault).toBool();
	_minPrefixLength = settings.value(Settings::CompletionMinPrefixLengthKey, Settings::CompletionMinPrefixLengthDefault).toInt();
}

bool MessageCompletion::setSources(const QStringList& changedPaths, QByteArray diff)
{
	// A word no longer than the prefix that opens the list is already typed out by the time it opens.
	// Ctrl+Space waits for no prefix, so without completions while typing the floor is two letters.
	const int minLetters = _autoPopup ? _minPrefixLength + 1 : 2;
	Sources sources{ changedPaths, wheathash64(diff.constData(), uint64_t(diff.size())), minLetters };
	if (sources == _sources)
		return false;
	_sources = std::move(sources);

	_words = completionWordsFor(changedPaths, std::move(diff), minLetters);
	std::sort(_words.begin(), _words.end(),
		[](const QString& l, const QString& r) { return l.compare(r, Qt::CaseInsensitive) < 0; });
	return true;
}

QString MessageCompletion::prefixAtEndOf(QStringView textBeforeCursor)
{
	qsizetype start = textBeforeCursor.size();
	while (start > 0 && isCompletionTokenChar(textBeforeCursor[start - 1]))
		--start;
	return textBeforeCursor.sliced(start).toString();
}

bool MessageCompletion::offeredAfterKey(const QString& prefix, bool offeredNow) const
{
	// Without completions while typing, a list opened by Ctrl+Space still follows further typing
	return _autoPopup ? prefix.length() >= _minPrefixLength : offeredNow && !prefix.isEmpty();
}

QStringList MessageCompletion::completionsOf(const QString& prefix) const
{
	QStringList completions;
	std::copy_if(_words.begin(), _words.end(), std::back_inserter(completions),
		[&prefix](const QString& word) { return word.startsWith(prefix, Qt::CaseInsensitive); });
	if (completions.size() == 1 && completions.front() == prefix)
		return {};

	std::stable_partition(completions.begin(), completions.end(),
		[&prefix](const QString& word) { return word.startsWith(prefix, Qt::CaseSensitive); });
	return completions;
}
