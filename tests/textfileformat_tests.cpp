#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QStringDecoder>
#include <QStringEncoder>
RESTORE_COMPILER_WARNINGS

#include "textfileformat.h"

#include <algorithm>

namespace {

// Decodes and encodes back with the format the decoding found
QByteArray roundTrip(const QByteArray& bytes, const QString& encoding = {})
{
	const auto decoded = decodeTextFile(bytes, encoding);
	REQUIRE(decoded.has_value());
	const auto encoded = encodeTextFile(decoded->text, decoded->format);
	REQUIRE(encoded.has_value());
	return *encoded;
}

} // namespace

TEST_CASE("UTF-8 text without a byte order mark is read as UTF-8 and written back unchanged", "[textfileformat]")
{
	const QByteArray bytes = QStringLiteral("Grüße\nсвіт\n").toUtf8();
	const auto decoded = decodeTextFile(bytes);
	REQUIRE(decoded.has_value());
	CHECK(decoded->text == QStringLiteral("Grüße\nсвіт\n"));
	CHECK(decoded->format == TextFileFormat{});
	CHECK(roundTrip(bytes) == bytes);
}

TEST_CASE("Empty bytes are an empty UTF-8 text with LF line endings", "[textfileformat]")
{
	const auto decoded = decodeTextFile({});
	REQUIRE(decoded.has_value());
	CHECK(decoded->text.isEmpty());
	CHECK(decoded->format == TextFileFormat{});
}

TEST_CASE("CRLF line endings read as LF and are written back as CRLF", "[textfileformat]")
{
	const QByteArray bytes{ "one\r\ntwo\r\n" };
	const auto decoded = decodeTextFile(bytes);
	REQUIRE(decoded.has_value());
	CHECK(decoded->text == QStringLiteral("one\ntwo\n"));
	CHECK(decoded->format.lineEnding == LineEnding::CRLF);
	CHECK(roundTrip(bytes) == bytes);
}

TEST_CASE("CR line endings read as LF and are written back as CR", "[textfileformat]")
{
	const QByteArray bytes{ "one\rtwo\r" };
	const auto decoded = decodeTextFile(bytes);
	REQUIRE(decoded.has_value());
	CHECK(decoded->text == QStringLiteral("one\ntwo\n"));
	CHECK(decoded->format.lineEnding == LineEnding::CR);
	CHECK(roundTrip(bytes) == bytes);
}

TEST_CASE("Mixed line endings are written as the most common one; a tie goes to LF", "[textfileformat]")
{
	const auto mostlyCrlf = decodeTextFile("a\r\nb\r\nc\nd");
	REQUIRE(mostlyCrlf.has_value());
	CHECK(mostlyCrlf->format.lineEnding == LineEnding::CRLF);
	CHECK(roundTrip("a\r\nb\r\nc\nd") == "a\r\nb\r\nc\r\nd");

	const auto tie = decodeTextFile("a\r\nb\nc");
	REQUIRE(tie.has_value());
	CHECK(tie->format.lineEnding == LineEnding::LF);
}

TEST_CASE("A UTF-8 byte order mark is kept out of the text and written back; a U+FEFF after it is text", "[textfileformat]")
{
	const QByteArray bytes = QByteArray{ "\xEF\xBB\xBF" } + QByteArray{ "\xEF\xBB\xBF" } + "text";
	const auto decoded = decodeTextFile(bytes);
	REQUIRE(decoded.has_value());
	CHECK(decoded->format.encoding == QStringLiteral("UTF-8"));
	CHECK(decoded->format.byteOrderMark);
	CHECK(decoded->text == QString{ QChar::ByteOrderMark } + QStringLiteral("text"));
	CHECK(roundTrip(bytes) == bytes);
}

TEST_CASE("UTF-16 with a byte order mark is read in its byte order and written back unchanged", "[textfileformat]")
{
	const QString text = QStringLiteral("Grüße\r\nсвіт");
	for (const QStringConverter::Encoding encoding : { QStringConverter::Utf16LE, QStringConverter::Utf16BE })
	{
		QStringEncoder encoder{ encoding, QStringConverter::Flag::WriteBom };
		const QByteArray bytes = encoder(text);
		const auto decoded = decodeTextFile(bytes);
		REQUIRE(decoded.has_value());
		CHECK(decoded->format.encoding == QString::fromLatin1(QStringConverter::nameForEncoding(encoding)));
		CHECK(decoded->format.byteOrderMark);
		CHECK(decoded->format.lineEnding == LineEnding::CRLF);
		CHECK(decoded->text == QStringLiteral("Grüße\nсвіт"));
		CHECK(roundTrip(bytes) == bytes);
	}
}

TEST_CASE("Bytes that are not valid UTF-8 fail as invalid text even where only the last sequence is cut short", "[textfileformat]")
{
	const auto invalid = decodeTextFile("caf\xE9 au lait");
	REQUIRE_FALSE(invalid.has_value());
	CHECK(invalid.error().kind == TextDecodingError::Kind::InvalidText);

	const auto truncated = decodeTextFile(QByteArray{ "end \xD0" });
	REQUIRE_FALSE(truncated.has_value());
	CHECK(truncated.error().kind == TextDecodingError::Kind::InvalidText);
}

TEST_CASE("UTF-16 cut short by a byte fails as invalid text", "[textfileformat]")
{
	QStringEncoder encoder{ QStringConverter::Utf16LE, QStringConverter::Flag::WriteBom };
	QByteArray bytes = encoder(QStringLiteral("text"));
	bytes.chop(1);
	const auto decoded = decodeTextFile(bytes);
	REQUIRE_FALSE(decoded.has_value());
	CHECK(decoded.error().kind == TextDecodingError::Kind::InvalidText);
}

TEST_CASE("A Latin-1 file starting with a question mark keeps it: Latin-1 has no byte order mark", "[textfileformat]")
{
	const QByteArray bytes{ "?caf\xE9" };
	const auto decoded = decodeTextFile(bytes, QStringLiteral("ISO-8859-1"));
	REQUIRE(decoded.has_value());
	CHECK_FALSE(decoded->format.byteOrderMark);
	CHECK(decoded->text == QStringLiteral("?café"));
	CHECK(roundTrip(bytes, QStringLiteral("ISO-8859-1")) == bytes);
}

TEST_CASE("A NUL character makes the bytes binary", "[textfileformat]")
{
	const auto decoded = decodeTextFile(QByteArray{ "text\0more", 9 });
	REQUIRE_FALSE(decoded.has_value());
	CHECK(decoded.error().kind == TextDecodingError::Kind::Binary);
}

TEST_CASE("An encoding Qt cannot convert fails as unsupported", "[textfileformat]")
{
	const auto decoded = decodeTextFile("text", QStringLiteral("no-such-encoding"));
	REQUIRE_FALSE(decoded.has_value());
	CHECK(decoded.error().kind == TextDecodingError::Kind::UnsupportedEncoding);
	CHECK_FALSE(encodeTextFile(QStringLiteral("text"), TextFileFormat{ .encoding = QStringLiteral("no-such-encoding") }).has_value());
}

TEST_CASE("Bytes read in a given encoding are written back in it", "[textfileformat]")
{
	const QByteArray latin1{ "caf\xE9\n" };
	const auto decoded = decodeTextFile(latin1, QStringLiteral("ISO-8859-1"));
	REQUIRE(decoded.has_value());
	CHECK(decoded->text == QStringLiteral("café\n"));
	CHECK(roundTrip(latin1, QStringLiteral("ISO-8859-1")) == latin1);

	// Only where Qt converts through ICU
	if (QStringDecoder{ "Windows-1251" }.isValid())
	{
		const QByteArray cyrillic{ "\xCF\xF0\xE8\xE2\xB3\xF2" };
		const auto cyrillicText = decodeTextFile(cyrillic, QStringLiteral("Windows-1251"));
		REQUIRE(cyrillicText.has_value());
		CHECK(cyrillicText->text == QStringLiteral("Привіт"));
		CHECK(roundTrip(cyrillic, QStringLiteral("Windows-1251")) == cyrillic);
	}
}

TEST_CASE("Encoding fails on a character the encoding lacks and names the character and its line", "[textfileformat]")
{
	const auto encoded = encodeTextFile(QStringLiteral("plain\nprice: 5€\n"), TextFileFormat{ .encoding = QStringLiteral("ISO-8859-1") });
	REQUIRE_FALSE(encoded.has_value());
	CHECK(encoded.error().contains(QStringLiteral("U+20AC")));
	CHECK(encoded.error().contains(QStringLiteral("line 2")));
}

TEST_CASE("The editor encodings start with the Unicode ones and include Latin-1 on every build", "[textfileformat]")
{
	const std::vector<EditorEncoding>& encodings = editorEncodings();
	REQUIRE(encodings.size() >= 4);
	CHECK(encodings[0].encoding == QStringLiteral("UTF-8"));
	CHECK_FALSE(encodings[0].byteOrderMark);
	CHECK(encodings[1].byteOrderMark);
	CHECK(std::ranges::any_of(encodings, [](const EditorEncoding& e) { return e.encoding == QStringLiteral("ISO-8859-1"); }));
}
