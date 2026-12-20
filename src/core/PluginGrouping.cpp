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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#include "PluginGrouping.h"

#include <algorithm>

#include <QCoreApplication>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <utility>

#include "WorkstationPaths.h"

namespace mxm
{

namespace
{

const QRegularExpression kVariantPattern(
	QStringLiteral("^(?:x\\d+|\\d+(?:ch|chs|channel|channels|band|bands|out|outs|output|outputs|way|ways|voice|voices|slot|slots))$"));
const QRegularExpression kSeparatedSuffix(
	QStringLiteral("[-_](?:sc|sidechain|lr|ms|mono|stereo|m|s)$"),
	QRegularExpression::CaseInsensitiveOption);
const QRegularExpression kAttachedAbbreviation(QStringLiteral("(?:SC|LR|MS|M|S)$"));
const QRegularExpression kAttachedPattern(QStringLiteral("(?:[xX]\\d+|\\d+)$"));
const QRegularExpression kEmailPattern(QStringLiteral("<[^>]*>"));
const QRegularExpression kCollaboratorPattern(
	QStringLiteral("\\s*(?:,|&|\\band\\b)\\s*"),
	QRegularExpression::CaseInsensitiveOption);
const QRegularExpression kTrailingQualifier(
	QStringLiteral("\\s+(?:plugins?|lv2|ladspa|vst2?|vst3|clap)$"),
	QRegularExpression::CaseInsensitiveOption);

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
		if (ch.isLetterOrNumber()) { result.append(ch.toLower()); }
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
		const int start = index;
		while (index < length && !text.at(index).isSpace()) { ++index; }
		if (start == index) { break; }
		WordToken token{text.mid(start, index - start), {}, start, index};
		token.normalized = normalizeText(token.text);
		if (!token.normalized.isEmpty()) { tokens.push_back(std::move(token)); }
	}
	return tokens;
}

auto isVariantWord(const QString& normalized) -> bool
{
	static const QSet<QString> variantWords = {
		QStringLiteral("mono"), QStringLiteral("stereo"), QStringLiteral("leftright"),
		QStringLiteral("midside"), QStringLiteral("lr"), QStringLiteral("ms"),
		QStringLiteral("single"), QStringLiteral("dual"), QStringLiteral("directout"),
		QStringLiteral("surround"), QStringLiteral("jointstereo"), QStringLiteral("truestereo")
	};
	return variantWords.contains(normalized);
}

// Returns the number of characters to trim from the end of this token, or 0.
auto variantSuffixLength(const WordToken& token, const QString& formatToken) -> int
{
	if ((!formatToken.isEmpty() && token.normalized == formatToken)
		|| isVariantWord(token.normalized) || kVariantPattern.match(token.normalized).hasMatch())
	{
		return token.text.size();
	}

	QString text = token.text;
	int trimmed = 0;
	for (;;)
	{
		// Separator-delimited short modes such as "-SC", "_LR", or "-Mono".
		const auto separated = kSeparatedSuffix.match(text);
		if (separated.hasMatch())
		{
			const int length = separated.capturedLength();
			text.chop(length);
			trimmed += length;
			continue;
		}

		// Attached abbreviation suffixes such as CS10QM and CS10QM-SC.
		// Require a numeric body for single-letter M/S suffixes to avoid
		// stripping ordinary words that happen to end in those letters.
		const auto abbreviation = kAttachedAbbreviation.match(text);
		if (abbreviation.hasMatch())
		{
			const QString base = text.left(abbreviation.capturedStart());
			const int length = abbreviation.capturedLength();
			const bool hasNumericBody = std::any_of(base.cbegin(), base.cend(),
				[](QChar ch) { return ch.isDigit(); });
			if (normalizeText(base).size() >= 2 && (length != 1 || hasNumericBody))
			{
				text.chop(length);
				trimmed += length;
				continue;
			}
		}

		// Attached scale/version markers such as "ZamCompX2" or "Patchbay16".
		const auto pattern = kAttachedPattern.match(text);
		if (pattern.hasMatch()
			&& normalizeText(text.left(pattern.capturedStart())).size() >= 2)
		{
			const int length = pattern.capturedLength();
			text.chop(length);
			trimmed += length;
			continue;
		}
		break;
	}
	return trimmed;
}

auto trimFamilySuffix(QString& family) -> void
{
	family = family.trimmed();
	static const QString trailing = QStringLiteral("([-_/");
	int end = family.size();
	while (end > 0)
	{
		const QChar last = family.at(end - 1);
		if (!last.isSpace() && last != QLatin1Char(0x7b) && !trailing.contains(last)) { break; }
		--end;
	}
	family = family.left(end).trimmed();
}

auto cleanPublisherVendor(const QString& rawVendor) -> QString
{
	QString cleaned = rawVendor;
	cleaned.remove(kEmailPattern);
	cleaned = cleaned.trimmed();

	// Keep the primary publisher when a descriptor lists collaborators.
	const QStringList parts = cleaned.split(kCollaboratorPattern, Qt::SkipEmptyParts);
	if (!parts.isEmpty()) { cleaned = parts.first().trimmed(); }

	// Format qualifiers at the end of vendor names are not publisher names.
	for (;;)
	{
		const auto match = kTrailingQualifier.match(cleaned);
		if (!match.hasMatch()) { break; }
		cleaned.truncate(match.capturedStart());
		cleaned = cleaned.trimmed();
	}
	return cleaned;
}

auto leadingBrandToken(const QString& displayName) -> QString
{
	const QString trimmed = displayName.trimmed();
	int end = 0;
	while (end < trimmed.size() && !trimmed.at(end).isSpace()) { ++end; }
	QString token = trimmed.left(end);
	static const QString leadingPunctuation = QStringLiteral("\"'([");
	while (!token.isEmpty() && leadingPunctuation.contains(token.front()))
		token.remove(0, 1);
	return token;
}

} // namespace

PluginGroupInfo classifyPluginFamily(const QString& displayName,
	const QString& vendor, const QString& formatName)
{
	PluginGroupInfo result;
	const QString name = displayName.trimmed();
	const QString vendorKey = normalizeText(vendor);
	const auto familyKey = [&](const QString& key) {
		return vendorKey + QLatin1Char('\x1f') + key;
	};
	result.familyName = name;
	result.familyNameKey = normalizeText(name);
	result.familyKey = familyKey(result.familyNameKey);
	if (name.isEmpty()) { return result; }

	const QVector<WordToken> tokens = tokenizeWords(name);
	if (tokens.isEmpty()) { return result; }
	const QString formatToken = normalizeText(formatName);

	int cutEnd = name.size();
	int tokenIndex = static_cast<int>(tokens.size()) - 1;
	bool stripped = false;
	while (tokenIndex >= 0)
	{
		// Recognize the two-word "Direct Out" variant in addition to DirectOut.
		if (tokenIndex >= 1 && tokens[tokenIndex].normalized == QStringLiteral("out")
			&& tokens[tokenIndex - 1].normalized == QStringLiteral("direct"))
		{
			cutEnd = tokens[tokenIndex - 1].start;
			stripped = true;
			tokenIndex -= 2;
			continue;
		}

		const int suffixLength = variantSuffixLength(tokens[tokenIndex], formatToken);
		if (suffixLength <= 0) { break; }
		cutEnd = tokens[tokenIndex].end - suffixLength;
		stripped = true;
		// Stop once a partial suffix is stripped from inside a token so earlier
		// tokens (e.g. "Stereo" in "ACME Stereo Comp-SC") are not eaten too.
		if (suffixLength < tokens[tokenIndex].text.size()) { break; }
		--tokenIndex;
	}
	if (!stripped) { return result; }

	QString family = name.left(cutEnd);
	trimFamilySuffix(family);
	if (family.isEmpty()) { return result; }

	result.familyName = family;
	result.familyNameKey = normalizeText(family);
	result.variantName = name.mid(cutEnd).trimmed();
	result.familyKey = familyKey(result.familyNameKey);
	result.hasVariant = true;
	return result;
}

QVector<PluginPublisherInfo> assignPluginPublishers(
	const QVector<PluginPublisherCandidate>& families)
{
	struct Brand
	{
		QString text;
		QString key;
		QString normalized;
	};
	QVector<Brand> brands;
	brands.reserve(families.size());
	QHash<QString, QString> recognizedBrandLabels;
	for (const PluginPublisherCandidate& family : families)
	{
		const QString text = leadingBrandToken(family.familyName);
		const Brand brand{text, text.toLower(), normalizeText(text)};
		brands.push_back(brand);
		if (brand.normalized.isEmpty()) { continue; }

		const bool symbolBrand = text.contains(QLatin1Char('*'))
			|| text.contains(QLatin1Char('+')) || text.contains(QLatin1Char('#'));
		bool vendorMatchesBrand = false;
		if (!symbolBrand && brand.normalized.size() >= 2)
		{
			for (const QString& vendor : family.vendors)
			{
				const QString vendorKey = normalizeText(cleanPublisherVendor(vendor));
				if (!vendorKey.isEmpty() && vendorKey.startsWith(brand.normalized))
				{
					vendorMatchesBrand = true;
					break;
				}
			}
		}
		if ((symbolBrand || vendorMatchesBrand)
			&& !recognizedBrandLabels.contains(brand.key))
		{
			recognizedBrandLabels.insert(brand.key, text);
		}
	}

	QVector<PluginPublisherInfo> result;
	result.reserve(families.size());
	for (int index = 0; index < families.size(); ++index)
	{
		const Brand& brand = brands[index];
		if (!brand.normalized.isEmpty() && recognizedBrandLabels.contains(brand.key))
		{
			result.push_back({recognizedBrandLabels.value(brand.key),
				QStringLiteral("pub:") + brand.key});
			continue;
		}

		QString publisher;
		for (const QString& vendor : families[index].vendors)
		{
			publisher = cleanPublisherVendor(vendor);
			if (!publisher.isEmpty()) { break; }
		}
		if (publisher.isEmpty()) { publisher = brand.text; }
		if (publisher.isEmpty()) { publisher = QStringLiteral("Unknown"); }
		const QString publisherKey = normalizeText(publisher);
		result.push_back({publisher, QStringLiteral("pub:")
			+ (publisherKey.isEmpty() ? publisher.toLower() : publisherKey)});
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
	const auto appendUnique = [](QStringList& list, const QString& value)
	{
		if (!list.contains(value)) { list.append(value); }
	};
	const auto lessNoCase = [](const QString& left, const QString& right)
	{
		return QString::compare(left, right, Qt::CaseInsensitive) < 0;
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
		const PluginGroupInfo info = classifyPluginFamily(
			entry.displayName, entry.vendor, entry.format);
		const QString key = groupAcrossFormats ? info.familyNameKey : info.familyKey;
		int familyIndex = familyByKey.value(key, -1);
		if (familyIndex < 0)
		{
			familyIndex = static_cast<int>(families.size());
			familyByKey.insert(key, familyIndex);
			families.push_back({info.familyName, {}, {}});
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
				return lessNoCase(left.format, right.format);
			});
		for (const int entryIndex : family.entryIndices)
			appendUnique(family.formats, entries[entryIndex].format);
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
			if (!vendor.isEmpty()) { appendUnique(vendors, vendor); }
		}
		publisherCandidates.push_back({family.label, vendors});
	}
	const QVector<PluginPublisherInfo> publisherAssignments =
		assignPluginPublishers(publisherCandidates);

	struct PublisherBucket
	{
		QString label;
		QList<int> familyIndices;
		int pluginCount = 0;
		QStringList formats;
	};
	QVector<PublisherBucket> publishers;
	QHash<QString, int> publisherByKey;
	for (int familyIndex = 0; familyIndex < families.size(); ++familyIndex)
	{
		const PluginPublisherInfo& info = publisherAssignments[familyIndex];
		int publisherIndex = publisherByKey.value(info.key, -1);
		if (publisherIndex < 0)
		{
			publisherIndex = static_cast<int>(publishers.size());
			publisherByKey.insert(info.key, publisherIndex);
			publishers.push_back({info.label, {}, 0, {}});
		}
		PublisherBucket& bucket = publishers[publisherIndex];
		bucket.familyIndices.append(familyIndex);
		bucket.pluginCount += families[familyIndex].entryIndices.size();
		for (const QString& format : families[familyIndex].formats)
			appendUnique(bucket.formats, format);
	}
	for (PublisherBucket& publisher : publishers)
		publisher.formats.sort(Qt::CaseInsensitive);

	const auto familyLabel = [&](int familyIndex)
	{
		const FamilyBucket& family = families[familyIndex];
		return family.entryIndices.size() > 1
			? tr("%1 (%2)").arg(family.label).arg(family.entryIndices.size())
			: entries[family.entryIndices.first()].displayName;
	};
	for (PublisherBucket& publisher : publishers)
	{
		std::sort(publisher.familyIndices.begin(), publisher.familyIndices.end(),
			[&](int l, int r) { return lessNoCase(familyLabel(l), familyLabel(r)); });
	}
	std::sort(publishers.begin(), publishers.end(),
		[&](const PublisherBucket& l, const PublisherBucket& r)
		{
			return lessNoCase(l.label, r.label);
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
		if (family.entryIndices.isEmpty()) { return; }
		if (family.entryIndices.size() == 1)
		{
			parentChildren.push_back(itemNode(family.entryIndices.first()));
			return;
		}
		PluginTreeNode node;
		node.kind = PluginTreeNode::Kind::Family;
		node.label = familyLabel(familyIndex);
		node.toolTip = tr("Expand to show %1 related variants")
			.arg(family.entryIndices.size());
		node.pluginCount = family.entryIndices.size();
		node.formats = family.formats;
		node.children.reserve(family.entryIndices.size());
		for (const int entryIndex : family.entryIndices)
			node.children.push_back(itemNode(entryIndex));
		parentChildren.push_back(std::move(node));
	};

	QVector<PluginTreeNode> result;
	result.reserve(publishers.size());
	for (const PublisherBucket& publisher : publishers)
	{
		if (publisher.familyIndices.size() > 1)
		{
			PluginTreeNode node;
			node.kind = PluginTreeNode::Kind::Publisher;
			node.label = tr("%1 (%2)").arg(publisher.label).arg(publisher.pluginCount);
			node.toolTip = tr("Expand to show %1 plugins from this publisher")
				.arg(publisher.pluginCount);
			node.pluginCount = publisher.pluginCount;
			node.formats = publisher.formats;
			for (const int familyIndex : publisher.familyIndices)
				addFamily(node.children, familyIndex);
			result.push_back(std::move(node));
		}
		else if (!publisher.familyIndices.isEmpty())
		{
			addFamily(result, publisher.familyIndices.first());
		}
	}
	std::sort(result.begin(), result.end(),
		[&](const PluginTreeNode& l, const PluginTreeNode& r)
		{
			return lessNoCase(l.label, r.label);
		});
	return result;
}

QString catalogLookupIdForSubPlugin(const Plugin::Descriptor* desc,
	const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	if (desc == nullptr || desc->name == nullptr) { return {}; }
	const QString descName = QString::fromUtf8(desc->name);
	const auto attributeId = [&](const char* attribute, const QString& prefix)
	{
		const QString value = key.attributes.value(QString::fromLatin1(attribute));
		return value.isEmpty() ? QString() : prefix + value;
	};
	if (descName == QStringLiteral("lv2instrument")
		|| descName == QStringLiteral("lv2effect"))
		return attributeId("uri", QStringLiteral("lv2:"));
	if (descName == QStringLiteral("vst3instrument")
		|| descName == QStringLiteral("vst3effect"))
		return attributeId("cid", QStringLiteral("vst3:"));
	if (descName == QStringLiteral("ladspaeffect"))
	{
		const QString file = key.attributes.value(QStringLiteral("file"));
		const QString plugin = key.attributes.value(QStringLiteral("plugin"));
		const bool hasPathSeparator = file.contains(QLatin1Char('/'))
			|| file.contains(QLatin1Char('\\')) || QFileInfo(file).isAbsolute();
		const QString canonicalLoc = file.isEmpty()
			? key.name
			: (hasPathSeparator ? WorkstationPaths::normalizePath(file) : file);
		return QStringLiteral("ladspa:") + canonicalLoc + QLatin1Char(':') + plugin;
	}
	if (descName == QStringLiteral("vestige")
		|| descName == QStringLiteral("vsteffect"))
	{
		const QString file = key.attributes.value(QStringLiteral("file"));
		if (file.isEmpty()) { return {}; }
		return QStringLiteral("vst2:") + WorkstationPaths::canonicalDedupeKey(
			WorkstationPaths::resolveVst2Path(file));
	}
	return {};
}

} // namespace mxm
