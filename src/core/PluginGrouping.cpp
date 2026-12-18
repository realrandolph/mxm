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

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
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

auto cleanPublisherVendor(const QString& rawVendor) -> QString
{
	QString cleaned = rawVendor;
	static const QRegularExpression emailPattern(QStringLiteral("<[^>]*>"));
	cleaned.remove(emailPattern);
	cleaned = cleaned.trimmed();

	// Keep the primary publisher when a descriptor lists collaborators.
	static const QRegularExpression collaboratorPattern(
		QStringLiteral("\\s*(?:,|&|\\band\\b)\\s*"),
		QRegularExpression::CaseInsensitiveOption);
	const QStringList parts = cleaned.split(collaboratorPattern, Qt::SkipEmptyParts);
	if (!parts.isEmpty())
	{
		cleaned = parts.first().trimmed();
	}

	// Format qualifiers at the end of vendor names are not publisher names.
	static const QRegularExpression trailingQualifier(
		QStringLiteral("\\s+(?:plugins?|lv2|ladspa|vst2?|vst3|clap)$"),
		QRegularExpression::CaseInsensitiveOption);
	for (;;)
	{
		const auto match = trailingQualifier.match(cleaned);
		if (!match.hasMatch())
		{
			break;
		}
		cleaned.truncate(match.capturedStart());
		cleaned = cleaned.trimmed();
	}
	return cleaned;
}

auto leadingBrandToken(const QString& displayName) -> QString
{
	const QString trimmed = displayName.trimmed();
	int end = 0;
	while (end < trimmed.size() && !trimmed.at(end).isSpace())
	{
		++end;
	}
	QString token = trimmed.left(end).trimmed();
	while (!token.isEmpty()
		&& (token.front() == QLatin1Char('"') || token.front() == QLatin1Char('\'')
			|| token.front() == QLatin1Char('(') || token.front() == QLatin1Char('[')))
	{
		token.remove(0, 1);
	}
	return token;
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

QVector<PluginPublisherInfo> assignPluginPublishers(
	const QVector<PluginPublisherCandidate>& families)
{
	QVector<PluginPublisherInfo> result;
	result.reserve(families.size());
	if (families.isEmpty())
	{
		return result;
	}

	QVector<QString> brandTokens;
	brandTokens.reserve(families.size());
	QHash<QString, QString> recognizedBrandLabels;
	for (const PluginPublisherCandidate& family : families)
	{
		const QString brand = leadingBrandToken(family.familyName);
		brandTokens.push_back(brand);
		const QString brandKey = brand.toLower();
		const QString normalizedBrand = normalizeText(brand);
		if (normalizedBrand.isEmpty())
		{
			continue;
		}

		const bool symbolBrand = brand.contains(QLatin1Char('*'))
			|| brand.contains(QLatin1Char('+'))
			|| brand.contains(QLatin1Char('#'));
		bool vendorMatchesBrand = false;
		if (!symbolBrand && normalizedBrand.size() >= 2)
		{
			for (const QString& vendor : family.vendors)
			{
				const QString vendorKey = normalizeText(cleanPublisherVendor(vendor));
				if (!vendorKey.isEmpty() && vendorKey.startsWith(normalizedBrand))
				{
					vendorMatchesBrand = true;
					break;
				}
			}
		}
		if ((symbolBrand || vendorMatchesBrand)
			&& !recognizedBrandLabels.contains(brandKey))
		{
			recognizedBrandLabels.insert(brandKey, brand);
		}
	}

	for (int index = 0; index < families.size(); ++index)
	{
		const PluginPublisherCandidate& family = families[index];
		const QString brandKey = brandTokens[index].toLower();
		const QString normalizedBrand = normalizeText(brandTokens[index]);
		if (!normalizedBrand.isEmpty() && recognizedBrandLabels.contains(brandKey))
		{
			result.push_back({recognizedBrandLabels.value(brandKey),
				QStringLiteral("pub:") + brandKey});
			continue;
		}

		QString publisher;
		for (const QString& vendor : family.vendors)
		{
			publisher = cleanPublisherVendor(vendor);
			if (!publisher.isEmpty())
			{
				break;
			}
		}
		if (publisher.isEmpty())
		{
			publisher = brandTokens[index];
		}
		if (publisher.isEmpty())
		{
			publisher = QStringLiteral("Unknown");
		}
		const QString publisherKey = normalizeText(publisher);
		result.push_back({publisher,
			QStringLiteral("pub:") + (publisherKey.isEmpty()
				? publisher.toLower() : publisherKey)});
	}
	return result;
}

QVector<PluginTreeNode> buildPluginGroupTree(
	const QVector<PluginGroupEntry>& entries, bool groupAcrossFormats)
{
	const auto tr = [](const char* text)
	{
		return QCoreApplication::translate("PluginGrouping", text);
	};

	struct FamilyBucket
	{
		QString label;
		QList<int> entryIndices;
		QStringList formats;
	};
	QVector<FamilyBucket> families;
	QHash<QString, int> familyByKey;
	for (int entryIndex = 0; entryIndex < entries.size(); ++entryIndex)
	{
		const PluginGroupEntry& entry = entries[entryIndex];
		const PluginGroupInfo groupInfo = classifyPluginFamily(
			entry.displayName, entry.vendor, entry.format);
		const QString key = groupAcrossFormats
			? groupInfo.familyNameKey : groupInfo.familyKey;
		int familyIndex = familyByKey.value(key, -1);
		if (familyIndex < 0)
		{
			familyIndex = static_cast<int>(families.size());
			familyByKey.insert(key, familyIndex);
			families.push_back({groupInfo.familyName, {}, {}});
		}
		families[familyIndex].entryIndices.append(entryIndex);
	}

	for (FamilyBucket& family : families)
	{
		std::sort(family.entryIndices.begin(), family.entryIndices.end(),
			[&](int l, int r)
			{
				const PluginGroupEntry& left = entries[l];
				const PluginGroupEntry& right = entries[r];
				const int cmp = QString::compare(left.displayName, right.displayName,
					Qt::CaseInsensitive);
				if (cmp != 0) { return cmp < 0; }
				return QString::compare(left.format, right.format,
					Qt::CaseInsensitive) < 0;
			});
		for (const int entryIndex : family.entryIndices)
		{
			const QString& format = entries[entryIndex].format;
			if (!family.formats.contains(format))
			{
				family.formats.append(format);
			}
		}
		family.formats.sort(Qt::CaseInsensitive);
	}

	QVector<PluginPublisherCandidate> publisherCandidates;
	publisherCandidates.reserve(families.size());
	for (const FamilyBucket& family : families)
	{
		QStringList vendors;
		for (const int entryIndex : family.entryIndices)
		{
			const QString& vendor = entries[entryIndex].vendor;
			if (!vendor.isEmpty() && !vendors.contains(vendor))
			{
				vendors.append(vendor);
			}
		}
		publisherCandidates.push_back({family.label, vendors});
	}
	const QVector<PluginPublisherInfo> publisherAssignments =
		assignPluginPublishers(publisherCandidates);

	struct PublisherBucket
	{
		QString label;
		QString key;
		QList<int> familyIndices;
		int pluginCount = 0;
		QStringList formats;
	};
	QVector<PublisherBucket> publishers;
	QHash<QString, int> publisherByKey;
	for (int familyIndex = 0; familyIndex < families.size(); ++familyIndex)
	{
		const PluginPublisherInfo& publisher = publisherAssignments[familyIndex];
		int publisherIndex = publisherByKey.value(publisher.key, -1);
		if (publisherIndex < 0)
		{
			publisherIndex = static_cast<int>(publishers.size());
			publisherByKey.insert(publisher.key, publisherIndex);
			publishers.push_back({publisher.label, publisher.key, {}, 0, {}});
		}
		PublisherBucket& bucket = publishers[publisherIndex];
		bucket.familyIndices.append(familyIndex);
		bucket.pluginCount += families[familyIndex].entryIndices.size();
		for (const QString& format : families[familyIndex].formats)
		{
			if (!bucket.formats.contains(format))
			{
				bucket.formats.append(format);
			}
		}
	}
	for (PublisherBucket& publisher : publishers)
	{
		publisher.formats.sort(Qt::CaseInsensitive);
	}

	const auto familyLabel = [&](int familyIndex)
	{
		const FamilyBucket& family = families[familyIndex];
		return family.entryIndices.size() > 1
			? tr("%1 (%2)").arg(family.label).arg(family.entryIndices.size())
			: entries[family.entryIndices.first()].displayName;
	};
	for (PublisherBucket& publisher : publishers)
	{
		std::sort(publisher.familyIndices.begin(),
			publisher.familyIndices.end(),
			[&](int l, int r)
			{
				return QString::compare(familyLabel(l), familyLabel(r),
					Qt::CaseInsensitive) < 0;
			});
	}
	std::sort(publishers.begin(), publishers.end(),
		[](const PublisherBucket& l, const PublisherBucket& r)
		{
			return QString::compare(l.label, r.label, Qt::CaseInsensitive) < 0;
		});

	const auto itemNode = [&](int entryIndex)
	{
		PluginTreeNode node;
		node.kind = PluginTreeNode::Kind::Item;
		node.label = entries[entryIndex].displayName;
		node.pluginCount = 1;
		node.entryIndex = entryIndex;
		node.formats = {entries[entryIndex].format};
		return node;
	};
	const auto addFamily = [&](QVector<PluginTreeNode>& parentChildren,
		int familyIndex)
	{
		const FamilyBucket& family = families[familyIndex];
		if (family.entryIndices.size() > 1)
		{
			PluginTreeNode node;
			node.kind = PluginTreeNode::Kind::Family;
			node.label = tr("%1 (%2)").arg(family.label)
				.arg(family.entryIndices.size());
			node.toolTip = tr("Expand to show %1 related variants")
				.arg(family.entryIndices.size());
			node.pluginCount = family.entryIndices.size();
			node.formats = family.formats;
			node.children.reserve(family.entryIndices.size());
			for (const int entryIndex : family.entryIndices)
			{
				node.children.push_back(itemNode(entryIndex));
			}
			parentChildren.push_back(std::move(node));
		}
		else if (!family.entryIndices.isEmpty())
		{
			parentChildren.push_back(itemNode(family.entryIndices.first()));
		}
	};

	struct TopEntry
	{
		QString label;
		int publisherIndex = -1;
		int familyIndex = -1;
	};
	QVector<TopEntry> topEntries;
	for (int publisherIndex = 0; publisherIndex < publishers.size();
		++publisherIndex)
	{
		const PublisherBucket& publisher = publishers[publisherIndex];
		if (publisher.familyIndices.size() > 1)
		{
			topEntries.push_back({tr("%1 (%2)").arg(publisher.label)
				.arg(publisher.pluginCount), publisherIndex, -1});
		}
		else if (!publisher.familyIndices.isEmpty())
		{
			const int familyIndex = publisher.familyIndices.first();
			topEntries.push_back({familyLabel(familyIndex), -1, familyIndex});
		}
	}
	std::sort(topEntries.begin(), topEntries.end(),
		[](const TopEntry& l, const TopEntry& r)
		{
			return QString::compare(l.label, r.label, Qt::CaseInsensitive) < 0;
		});

	QVector<PluginTreeNode> result;
	result.reserve(topEntries.size());
	for (const TopEntry& top : topEntries)
	{
		if (top.publisherIndex >= 0)
		{
			const PublisherBucket& publisher = publishers[top.publisherIndex];
			PluginTreeNode node;
			node.kind = PluginTreeNode::Kind::Publisher;
			node.label = top.label;
			node.toolTip = tr("Expand to show %1 plugins from this publisher")
				.arg(publisher.pluginCount);
			node.pluginCount = publisher.pluginCount;
			node.formats = publisher.formats;
			for (const int familyIndex : publisher.familyIndices)
			{
				addFamily(node.children, familyIndex);
			}
			result.push_back(std::move(node));
		}
		else if (top.familyIndex >= 0)
		{
			addFamily(result, top.familyIndex);
		}
	}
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
