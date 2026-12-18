/*
 * PluginGrouping.cpp - Generic metadata-based grouping of related plugin variants
 *
 * Copyright (c) 2026 MXM contributors
 *
 * This file is part of MXM (Musica ex Machina), a fork of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#include "PluginGrouping.h"

#include <algorithm>

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <utility>

#include "ConfigManager.h"
#include "WorkstationPaths.h"

namespace mxm
{

namespace
{

struct WordToken
{
	QString text;
	QString normalized;
	int start = 0;
	int end = 0;
};

auto normalizeText(const QString& text) -> QString
{
	QString result;
	result.reserve(text.size());
	for (const QChar ch : text)
	{
		if (ch.isLetterOrNumber())
		{
			result.append(ch.toLower());
		}
	}
	return result;
}

auto tokenizeWords(const QString& text) -> QVector<WordToken>
{
	QVector<WordToken> tokens;
	int index = 0;
	const int length = text.size();
	while (index < length)
	{
		while (index < length && text.at(index).isSpace()) { ++index; }
		if (index >= length) { break; }
		const int start = index;
		while (index < length && !text.at(index).isSpace()) { ++index; }
		WordToken token;
		token.text = text.mid(start, index - start);
		token.normalized = normalizeText(token.text);
		token.start = start;
		token.end = index;
		if (!token.normalized.isEmpty())
		{
			tokens.push_back(std::move(token));
		}
	}
	return tokens;
}

auto isVariantWord(const QString& normalized) -> bool
{
	static const QSet<QString> variantWords = {
		QStringLiteral("mono"),
		QStringLiteral("stereo"),
		QStringLiteral("leftright"),
		QStringLiteral("midside"),
		QStringLiteral("lr"),
		QStringLiteral("ms"),
		QStringLiteral("single"),
		QStringLiteral("dual"),
		QStringLiteral("directout"),
		QStringLiteral("surround"),
		QStringLiteral("jointstereo"),
		QStringLiteral("truestereo")
	};
	return variantWords.contains(normalized);
}

auto isVariantPattern(const QString& normalized) -> bool
{
	static const QRegularExpression patterns(
		QStringLiteral("^(?:x\\d+|\\d+(?:ch|chs|channel|channels|band|bands|out|outs|output|outputs|way|ways|voice|voices|slot|slots))$"));
	return patterns.match(normalized).hasMatch();
}

// Returns the number of characters to trim from the end of this token, or 0.
auto variantSuffixLength(const WordToken& token, const QString& formatToken) -> int
{
	if ((!formatToken.isEmpty() && token.normalized == formatToken)
		|| isVariantWord(token.normalized)
		|| isVariantPattern(token.normalized))
	{
		return token.text.size();
	}

	QString text = token.text;
	int trimmed = 0;
	for (;;)
	{
		// Separator-delimited short modes such as "-SC", "_LR", or "-Mono".
		static const QRegularExpression separatedSuffix(
			QStringLiteral("[-_](?:sc|sidechain|lr|ms|mono|stereo|m|s)$"),
			QRegularExpression::CaseInsensitiveOption);
		const auto separatedMatch = separatedSuffix.match(text);
		if (separatedMatch.hasMatch())
		{
			const int length = separatedMatch.capturedLength();
			text.chop(length);
			trimmed += length;
			continue;
		}

		// Attached abbreviation suffixes such as CS10QM and CS10QM-SC.
		// Require a numeric body for single-letter M/S suffixes to avoid
		// stripping ordinary words that happen to end in those letters.
		static const QRegularExpression attachedAbbreviation(
			QStringLiteral("(?:SC|LR|MS|M|S)$"));
		const auto abbreviationMatch = attachedAbbreviation.match(text);
		if (abbreviationMatch.hasMatch())
		{
			const QString base = text.left(abbreviationMatch.capturedStart());
			const bool singleLetter = abbreviationMatch.capturedLength() == 1;
			const bool hasNumericBody = std::any_of(base.cbegin(), base.cend(),
				[](QChar ch) { return ch.isDigit(); });
			if (normalizeText(base).size() >= 2
				&& (!singleLetter || hasNumericBody))
			{
				const int length = abbreviationMatch.capturedLength();
				text.chop(length);
				trimmed += length;
				continue;
			}
		}

		// Attached scale/version markers such as "ZamCompX2" or "Patchbay16".
		static const QRegularExpression attachedPattern(
			QStringLiteral("(?:[xX]\\d+|\\d+)$"));
		const auto match = attachedPattern.match(text);
		if (match.hasMatch())
		{
			const QString base = text.left(match.capturedStart());
			if (normalizeText(base).size() >= 2)
			{
				const int length = match.capturedLength();
				text.chop(length);
				trimmed += length;
				continue;
			}
		}
		break;
	}
	return trimmed;
}

auto trimFamilySuffix(QString& family) -> void
{
	family = family.trimmed();
	while (!family.isEmpty())
	{
		const QChar last = family.back();
		if (last.isSpace() || last == QLatin1Char('(') || last == QLatin1Char('[')
			|| last == QLatin1Char(0x7b) || last == QLatin1Char('-')
			|| last == QLatin1Char('_') || last == QLatin1Char('/'))
		{
			family.chop(1);
		}
		else
		{
			break;
		}
	}
	family = family.trimmed();
}

} // namespace

PluginGroupInfo classifyPluginFamily(const QString& displayName,
	const QString& vendor, const QString& formatName)
{
	PluginGroupInfo result;
	const QString name = displayName.trimmed();
	result.familyName = name;
	result.familyNameKey = normalizeText(name);
	result.familyKey = normalizeText(vendor) + QLatin1Char('\x1f')
		+ result.familyNameKey;
	if (name.isEmpty())
	{
		return result;
	}

	const QVector<WordToken> tokens = tokenizeWords(name);
	if (tokens.isEmpty())
	{
		return result;
	}
	const QString formatToken = normalizeText(formatName);

	int cutEnd = name.size();
	int tokenIndex = static_cast<int>(tokens.size()) - 1;
	bool stripped = false;
	while (tokenIndex >= 0)
	{
		// Recognize the two-word "Direct Out" variant in addition to DirectOut.
		if (tokenIndex >= 1
			&& tokens[tokenIndex].normalized == QStringLiteral("out")
			&& tokens[tokenIndex - 1].normalized == QStringLiteral("direct"))
		{
			cutEnd = tokens[tokenIndex - 1].start;
			stripped = true;
			tokenIndex -= 2;
			continue;
		}

		const int suffixLength = variantSuffixLength(tokens[tokenIndex], formatToken);
		if (suffixLength <= 0)
		{
			break;
		}
		cutEnd = tokens[tokenIndex].end - suffixLength;
		stripped = true;
		--tokenIndex;
	}

	if (!stripped)
	{
		return result;
	}

	QString family = name.left(cutEnd);
	trimFamilySuffix(family);
	if (family.isEmpty())
	{
		return result;
	}

	const QString variant = name.mid(cutEnd).trimmed();
	result.familyName = family;
	result.familyNameKey = normalizeText(family);
	result.variantName = variant;
	result.familyKey = normalizeText(vendor) + QLatin1Char('\x1f')
		+ result.familyNameKey;
	result.hasVariant = true;
	return result;
}

QString catalogLookupIdForSubPlugin(const Plugin::Descriptor* desc,
	const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	if (desc == nullptr || desc->name == nullptr)
	{
		return {};
	}
	const QString descName = QString::fromUtf8(desc->name);
	if (descName == QStringLiteral("lv2instrument")
		|| descName == QStringLiteral("lv2effect"))
	{
		const QString uri = key.attributes.value(QStringLiteral("uri"));
		return uri.isEmpty() ? QString() : QStringLiteral("lv2:") + uri;
	}
	if (descName == QStringLiteral("vst3instrument")
		|| descName == QStringLiteral("vst3effect"))
	{
		const QString cid = key.attributes.value(QStringLiteral("cid"));
		return cid.isEmpty() ? QString() : QStringLiteral("vst3:") + cid;
	}
	if (descName == QStringLiteral("ladspaeffect"))
	{
		const QString file = key.attributes.value(QStringLiteral("file"));
		const QString plugin = key.attributes.value(QStringLiteral("plugin"));
		const QString canonicalLoc = file.isEmpty()
			? key.name : WorkstationPaths::normalizePath(file);
		return QStringLiteral("ladspa:") + canonicalLoc
			+ QLatin1Char(':') + plugin;
	}
	if (descName == QStringLiteral("vestige")
		|| descName == QStringLiteral("vsteffect"))
	{
		const QString file = key.attributes.value(QStringLiteral("file"));
		if (file.isEmpty())
		{
			return {};
		}
		QString absolute = file;
		if (QFileInfo(file).isRelative())
		{
			const auto* config = ConfigManager::inst();
			if (config != nullptr && !config->vstDir().isEmpty())
			{
				absolute = QDir(config->vstDir()).filePath(file);
			}
		}
		return QStringLiteral("vst2:")
			+ WorkstationPaths::canonicalDedupeKey(absolute);
	}
	return {};
}

} // namespace mxm
