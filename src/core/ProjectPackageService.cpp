/*
 * ProjectPackageService.cpp - headless single-file portable package (.mxmp)
 *                             export, inspection, and import service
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

#include "ProjectPackageService.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <zlib.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTemporaryDir>

#include "DataFile.h"
#include "ProjectAssetService.h"
#include "ProjectHistoryService.h"
#include "ProjectSchema.h"
#include "ProjectStoragePaths.h"

namespace mxm
{

namespace
{

constexpr const char* kProjectEntryName = "project.mmp";
constexpr const char* kAssetManifestEntryName = "asset-manifest.json";
constexpr const char* kPackageManifestEntryName = "package-manifest.json";
constexpr const char* kResourcesPrefix = "resources/";
constexpr const char* kHistoryPrefix = "history/";
constexpr const char* kPackageFormatTag = "mxm-package";

constexpr std::uint32_t kZipLocalHeaderSig = 0x04034b50U;
constexpr std::uint32_t kZipCentralHeaderSig = 0x02014b50U;
constexpr std::uint32_t kZipEocdSig = 0x06054b50U;
constexpr std::uint16_t kZipMethodStored = 0U;
constexpr std::uint16_t kZipMethodDeflated = 8U;
constexpr std::uint16_t kZipVersionNeeded = 20U;
constexpr std::uint16_t kZipUtf8Flag = 0x0800U;
constexpr std::size_t kZipLocalHeaderSize = 30U;
constexpr std::size_t kZipCentralHeaderSize = 46U;
constexpr std::size_t kZipEocdSize = 22U;
constexpr std::size_t kZipMaxCommentLen = 65535U;

void appendLe16(QByteArray& out, std::uint16_t value)
{
	out.append(static_cast<char>(value & 0xFFU));
	out.append(static_cast<char>((value >> 8) & 0xFFU));
}

void appendLe32(QByteArray& out, std::uint32_t value)
{
	out.append(static_cast<char>(value & 0xFFU));
	out.append(static_cast<char>((value >> 8) & 0xFFU));
	out.append(static_cast<char>((value >> 16) & 0xFFU));
	out.append(static_cast<char>((value >> 24) & 0xFFU));
}

std::uint16_t readLe16(const unsigned char* ptr)
{
	return static_cast<std::uint16_t>(
		static_cast<std::uint16_t>(ptr[0])
		| (static_cast<std::uint16_t>(ptr[1]) << 8));
}

std::uint32_t readLe32(const unsigned char* ptr)
{
	return static_cast<std::uint32_t>(ptr[0])
		| (static_cast<std::uint32_t>(ptr[1]) << 8)
		| (static_cast<std::uint32_t>(ptr[2]) << 16)
		| (static_cast<std::uint32_t>(ptr[3]) << 24);
}

std::uint32_t computeCrc32(const QByteArray& data)
{
	uLong crc = crc32(0L, Z_NULL, 0);
	if (!data.isEmpty())
	{
		crc = crc32(crc,
			reinterpret_cast<const Bytef*>(data.constData()),
			static_cast<uInt>(data.size()));
	}
	return static_cast<std::uint32_t>(crc);
}

bool deflateRawBytes(const QByteArray& input, QByteArray& output)
{
	output.clear();
	if (input.isEmpty())
	{
		return true;
	}

	z_stream stream{};
	stream.zalloc = Z_NULL;
	stream.zfree = Z_NULL;
	stream.opaque = Z_NULL;

	if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
	{
		return false;
	}

	const uLong bound = deflateBound(&stream, static_cast<uLong>(input.size()));
	output.resize(static_cast<qsizetype>(bound));

	stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.constData()));
	stream.avail_in = static_cast<uInt>(input.size());
	stream.next_out = reinterpret_cast<Bytef*>(output.data());
	stream.avail_out = static_cast<uInt>(output.size());

	const int rc = deflate(&stream, Z_FINISH);
	const uLong totalOut = stream.total_out;
	deflateEnd(&stream);

	if (rc != Z_STREAM_END)
	{
		output.clear();
		return false;
	}

	output.resize(static_cast<qsizetype>(totalOut));
	return true;
}

bool inflateRawBytes(const QByteArray& compressed, std::uint32_t expectedSize, QByteArray& output)
{
	output.clear();
	if (expectedSize == 0U)
	{
		// Still validate a zero-output deflate stream cleanly if input is non-empty.
		if (compressed.isEmpty())
		{
			return true;
		}
	}

	z_stream stream{};
	stream.zalloc = Z_NULL;
	stream.zfree = Z_NULL;
	stream.opaque = Z_NULL;

	if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
	{
		return false;
	}

	stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.constData()));
	stream.avail_in = static_cast<uInt>(compressed.size());

	constexpr std::size_t kChunkSize = 65536U;
	output.reserve(static_cast<qsizetype>(std::min<std::uint64_t>(expectedSize, 16ULL * 1024ULL * 1024ULL)));
	char chunk[kChunkSize];

	int rc = Z_OK;
	do
	{
		stream.next_out = reinterpret_cast<Bytef*>(chunk);
		stream.avail_out = static_cast<uInt>(kChunkSize);
		rc = inflate(&stream, Z_NO_FLUSH);
		if (rc == Z_OK || rc == Z_STREAM_END)
		{
			const std::size_t produced = kChunkSize - static_cast<std::size_t>(stream.avail_out);
			if (produced > 0U)
			{
				const std::uint64_t newSize = static_cast<std::uint64_t>(output.size()) + produced;
				if (newSize > static_cast<std::uint64_t>(expectedSize) + 1024ULL)
				{
					inflateEnd(&stream);
					output.clear();
					return false;
				}
				output.append(chunk, static_cast<qsizetype>(produced));
			}
		}
		else
		{
			inflateEnd(&stream);
			output.clear();
			return false;
		}
	}
	while (rc != Z_STREAM_END);

	inflateEnd(&stream);
	return static_cast<std::uint64_t>(output.size()) == static_cast<std::uint64_t>(expectedSize);
}

bool isSafeArchivePath(const QString& entryPath)
{
	if (entryPath.isEmpty())
	{
		return false;
	}
	if (entryPath.contains(QChar('\0')))
	{
		return false;
	}
	if (entryPath.contains(QLatin1Char('\\')))
	{
		return false;
	}
	if (entryPath.startsWith(QLatin1Char('/')))
	{
		return false;
	}
	if (entryPath.size() >= 2 && entryPath[0].isLetter() && entryPath[1] == QLatin1Char(':'))
	{
		return false;
	}
	const QStringList parts = entryPath.split(QLatin1Char('/'), Qt::KeepEmptyParts);
	for (qsizetype i = 0; i < parts.size(); ++i)
	{
		const QString& part = parts[i];
		if (part == QStringLiteral("..") || part == QStringLiteral("."))
		{
			return false;
		}
		if (part.isEmpty() && i != parts.size() - 1)
		{
			return false;
		}
	}
	return true;
}

bool isPathWithinDirectory(const QString& candidatePath, const QString& baseDirPath)
{
	const QString cleanBase = QDir::cleanPath(QFileInfo(baseDirPath).absoluteFilePath());
	const QString cleanCand = QDir::cleanPath(QFileInfo(candidatePath).absoluteFilePath());
	if (cleanBase.isEmpty() || cleanCand.isEmpty())
	{
		return false;
	}
	const QString prefix = cleanBase.endsWith(QLatin1Char('/')) ? cleanBase : (cleanBase + QLatin1Char('/'));
#ifdef Q_OS_WIN
	return cleanCand.startsWith(prefix, Qt::CaseInsensitive);
#else
	return cleanCand.startsWith(prefix, Qt::CaseSensitive);
#endif
}

QString sanitizeProjectBaseName(const QString& rawName)
{
	QString out;
	out.reserve(rawName.size());
	for (const QChar ch : rawName.trimmed())
	{
		if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':')
			|| ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('"')
			|| ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('|')
			|| ch.unicode() < 32U)
		{
			out.append(QLatin1Char('_'));
		}
		else
		{
			out.append(ch);
		}
	}
	out = out.trimmed();
	while (out.endsWith(QLatin1Char('.')))
	{
		out.chop(1);
	}
	if (out.isEmpty() || out == QStringLiteral(".") || out == QStringLiteral(".."))
	{
		return QStringLiteral("project");
	}
	return out;
}

bool shouldExcludeHistoryFile(const QString& fileName)
{
	const QString lower = fileName.toLower();
	if (lower.contains(QStringLiteral(".sqlite")))
	{
		return true;
	}
	if (lower.endsWith(QStringLiteral(".lock")))
	{
		return true;
	}
	return false;
}

struct ZipWriteEntry
{
	QString name;
	QByteArray data;
};

struct ZipCentralRecord
{
	QString name;
	std::uint16_t method = 0U;
	std::uint32_t crc = 0U;
	std::uint32_t compressedSize = 0U;
	std::uint32_t uncompressedSize = 0U;
	std::uint32_t localHeaderOffset = 0U;
};

bool writeZipAtomically(const QString& outputPath, const std::vector<ZipWriteEntry>& entries, QString* errorOut)
{
	const QFileInfo outInfo(outputPath);
	if (!QDir().mkpath(outInfo.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create the destination folder for the package.");
		}
		return false;
	}

	QSaveFile file(outputPath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open the package file for writing.");
		}
		return false;
	}

	if (entries.size() > 65535U)
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("This project contains too many files for a single package.");
		}
		return false;
	}

	struct WrittenMeta
	{
		QByteArray nameUtf8;
		std::uint16_t method = 0U;
		std::uint32_t crc = 0U;
		std::uint32_t compressedSize = 0U;
		std::uint32_t uncompressedSize = 0U;
		std::uint32_t localOffset = 0U;
	};

	std::vector<WrittenMeta> metas;
	metas.reserve(entries.size());

	std::uint64_t currentOffset = 0U;
	constexpr std::uint64_t kMaxZip32 = 0xFFFFFFFFULL;

	for (const ZipWriteEntry& entry : entries)
	{
		QString normalizedName = entry.name;
		normalizedName.replace(QLatin1Char('\\'), QLatin1Char('/'));
		if (!isSafeArchivePath(normalizedName))
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("An unsafe file path was encountered while creating the package.");
			}
			return false;
		}

		const QByteArray nameUtf8 = normalizedName.toUtf8();
		if (static_cast<std::uint64_t>(nameUtf8.size()) > 65535ULL
			|| static_cast<std::uint64_t>(entry.data.size()) > kMaxZip32)
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("A file in this project exceeds the supported package size limit.");
			}
			return false;
		}

		const std::uint32_t crc = computeCrc32(entry.data);
		const std::uint32_t uncompressedSize = static_cast<std::uint32_t>(entry.data.size());

		std::uint16_t method = kZipMethodStored;
		QByteArray payload = entry.data;
		if (!entry.data.isEmpty())
		{
			QByteArray deflated;
			if (deflateRawBytes(entry.data, deflated)
				&& deflated.size() < entry.data.size())
			{
				method = kZipMethodDeflated;
				payload = std::move(deflated);
			}
		}

		const std::uint32_t compressedSize = static_cast<std::uint32_t>(payload.size());
		if (currentOffset > kMaxZip32)
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("This package exceeds the supported archive size limit.");
			}
			return false;
		}

		WrittenMeta meta;
		meta.nameUtf8 = nameUtf8;
		meta.method = method;
		meta.crc = crc;
		meta.compressedSize = compressedSize;
		meta.uncompressedSize = uncompressedSize;
		meta.localOffset = static_cast<std::uint32_t>(currentOffset);

		QByteArray localHeader;
		localHeader.reserve(static_cast<qsizetype>(kZipLocalHeaderSize) + nameUtf8.size());
		appendLe32(localHeader, kZipLocalHeaderSig);
		appendLe16(localHeader, kZipVersionNeeded);
		appendLe16(localHeader, kZipUtf8Flag);
		appendLe16(localHeader, method);
		appendLe16(localHeader, 0U); // mod time
		appendLe16(localHeader, 0x0021U); // mod date (1980-01-01)
		appendLe32(localHeader, crc);
		appendLe32(localHeader, compressedSize);
		appendLe32(localHeader, uncompressedSize);
		appendLe16(localHeader, static_cast<std::uint16_t>(nameUtf8.size()));
		appendLe16(localHeader, 0U); // extra len
		localHeader.append(nameUtf8);

		if (file.write(localHeader) != localHeader.size()
			|| (!payload.isEmpty() && file.write(payload) != payload.size()))
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("Could not write package data to disk.");
			}
			return false;
		}

		currentOffset += static_cast<std::uint64_t>(localHeader.size()) + static_cast<std::uint64_t>(payload.size());
		metas.push_back(std::move(meta));
	}

	const std::uint64_t centralDirOffset = currentOffset;
	QByteArray centralDir;
	for (const WrittenMeta& meta : metas)
	{
		appendLe32(centralDir, kZipCentralHeaderSig);
		appendLe16(centralDir, kZipVersionNeeded); // version made by
		appendLe16(centralDir, kZipVersionNeeded); // version needed
		appendLe16(centralDir, kZipUtf8Flag);
		appendLe16(centralDir, meta.method);
		appendLe16(centralDir, 0U); // mod time
		appendLe16(centralDir, 0x0021U); // mod date
		appendLe32(centralDir, meta.crc);
		appendLe32(centralDir, meta.compressedSize);
		appendLe32(centralDir, meta.uncompressedSize);
		appendLe16(centralDir, static_cast<std::uint16_t>(meta.nameUtf8.size()));
		appendLe16(centralDir, 0U); // extra len
		appendLe16(centralDir, 0U); // comment len
		appendLe16(centralDir, 0U); // disk start
		appendLe16(centralDir, 0U); // internal attrs
		appendLe32(centralDir, 0U); // external attrs
		appendLe32(centralDir, meta.localOffset);
		centralDir.append(meta.nameUtf8);
	}

	if (centralDirOffset > kMaxZip32 || static_cast<std::uint64_t>(centralDir.size()) > kMaxZip32)
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("This package exceeds the supported archive size limit.");
		}
		return false;
	}

	QByteArray eocd;
	eocd.reserve(static_cast<qsizetype>(kZipEocdSize));
	appendLe32(eocd, kZipEocdSig);
	appendLe16(eocd, 0U); // disk number
	appendLe16(eocd, 0U); // disk with central dir
	appendLe16(eocd, static_cast<std::uint16_t>(metas.size()));
	appendLe16(eocd, static_cast<std::uint16_t>(metas.size()));
	appendLe32(eocd, static_cast<std::uint32_t>(centralDir.size()));
	appendLe32(eocd, static_cast<std::uint32_t>(centralDirOffset));
	appendLe16(eocd, 0U); // comment len

	if (file.write(centralDir) != centralDir.size()
		|| file.write(eocd) != eocd.size()
		|| !file.commit())
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not finalize the package file on disk.");
		}
		return false;
	}
	return true;
}

bool readZipDirectory(const QByteArray& archiveBytes, std::vector<ZipCentralRecord>& recordsOut, QString* errorOut)
{
	recordsOut.clear();
	const auto fileSize = static_cast<std::size_t>(archiveBytes.size());
	if (fileSize < kZipEocdSize)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This file is not a valid MXM project package.");
		}
		return false;
	}

	const auto* base = reinterpret_cast<const unsigned char*>(archiveBytes.constData());
	const std::size_t searchLen = std::min(fileSize, kZipEocdSize + kZipMaxCommentLen);
	const std::size_t minOffset = fileSize - searchLen;

	bool foundEocd = false;
	std::size_t eocdPos = 0U;
	for (std::size_t offset = fileSize - kZipEocdSize; ; --offset)
	{
		if (readLe32(base + offset) == kZipEocdSig)
		{
			const std::uint16_t commentLen = readLe16(base + offset + 20U);
			if (offset + kZipEocdSize + commentLen == fileSize)
			{
				eocdPos = offset;
				foundEocd = true;
				break;
			}
		}
		if (offset == minOffset)
		{
			break;
		}
	}

	if (!foundEocd)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This file is not a valid MXM project package.");
		}
		return false;
	}

	const std::uint16_t entryCount = readLe16(base + eocdPos + 10U);
	const std::uint32_t cdSize = readLe32(base + eocdPos + 12U);
	const std::uint32_t cdOffset = readLe32(base + eocdPos + 16U);

	if (static_cast<std::uint64_t>(cdOffset) + static_cast<std::uint64_t>(cdSize) > static_cast<std::uint64_t>(eocdPos))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The package index appears to be damaged.");
		}
		return false;
	}

	std::size_t cursor = static_cast<std::size_t>(cdOffset);
	const std::size_t cdEnd = cursor + static_cast<std::size_t>(cdSize);
	recordsOut.reserve(entryCount);

	for (std::uint16_t i = 0U; i < entryCount; ++i)
	{
		if (cursor + kZipCentralHeaderSize > cdEnd)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The package index is incomplete or damaged.");
			}
			return false;
		}
		if (readLe32(base + cursor) != kZipCentralHeaderSig)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The package index contains invalid records.");
			}
			return false;
		}

		const std::uint16_t method = readLe16(base + cursor + 10U);
		const std::uint32_t crc = readLe32(base + cursor + 16U);
		const std::uint32_t compSize = readLe32(base + cursor + 20U);
		const std::uint32_t uncompSize = readLe32(base + cursor + 24U);
		const std::uint16_t nameLen = readLe16(base + cursor + 28U);
		const std::uint16_t extraLen = readLe16(base + cursor + 30U);
		const std::uint16_t commentLen = readLe16(base + cursor + 32U);
		const std::uint32_t localOffset = readLe32(base + cursor + 42U);

		const std::size_t totalRecordSize = kZipCentralHeaderSize + nameLen + extraLen + commentLen;
		if (cursor + totalRecordSize > cdEnd)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The package index contains a truncated entry.");
			}
			return false;
		}

		const QString entryName = QString::fromUtf8(
			reinterpret_cast<const char*>(base + cursor + kZipCentralHeaderSize),
			static_cast<qsizetype>(nameLen));

		if (!isSafeArchivePath(entryName))
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("This package contains an unsafe file path and cannot be opened.");
			}
			return false;
		}

		ZipCentralRecord rec;
		rec.name = entryName;
		rec.method = method;
		rec.crc = crc;
		rec.compressedSize = compSize;
		rec.uncompressedSize = uncompSize;
		rec.localHeaderOffset = localOffset;
		recordsOut.push_back(std::move(rec));

		cursor += totalRecordSize;
	}

	return true;
}

bool readZipEntryData(const QByteArray& archiveBytes, const ZipCentralRecord& rec, QByteArray& dataOut, QString* errorOut)
{
	dataOut.clear();
	const auto fileSize = static_cast<std::size_t>(archiveBytes.size());
	const auto localOffset = static_cast<std::size_t>(rec.localHeaderOffset);
	if (localOffset + kZipLocalHeaderSize > fileSize)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file entry inside the package is damaged.");
		}
		return false;
	}

	const auto* base = reinterpret_cast<const unsigned char*>(archiveBytes.constData());
	if (readLe32(base + localOffset) != kZipLocalHeaderSig)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file header inside the package is invalid.");
		}
		return false;
	}

	const std::uint16_t localNameLen = readLe16(base + localOffset + 26U);
	const std::uint16_t localExtraLen = readLe16(base + localOffset + 28U);
	const std::uint64_t dataStart = static_cast<std::uint64_t>(localOffset)
		+ kZipLocalHeaderSize + localNameLen + localExtraLen;
	if (dataStart + static_cast<std::uint64_t>(rec.compressedSize) > static_cast<std::uint64_t>(fileSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the package appears to be truncated.");
		}
		return false;
	}

	const QByteArray compressed = archiveBytes.mid(
		static_cast<qsizetype>(dataStart),
		static_cast<qsizetype>(rec.compressedSize));

	if (rec.method == kZipMethodStored)
	{
		if (static_cast<std::uint32_t>(compressed.size()) != rec.uncompressedSize)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("A stored file inside the package has an unexpected size.");
			}
			return false;
		}
		dataOut = compressed;
	}
	else if (rec.method == kZipMethodDeflated)
	{
		if (!inflateRawBytes(compressed, rec.uncompressedSize, dataOut))
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Could not decompress a file inside the package.");
			}
			return false;
		}
	}
	else
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This package uses an unsupported compression format.");
		}
		return false;
	}

	if (computeCrc32(dataOut) != rec.crc)
	{
		dataOut.clear();
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the package failed its integrity check.");
		}
		return false;
	}

	return true;
}

bool readAllBytes(const QString& path, QByteArray& out)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
	{
		return false;
	}
	out = f.readAll();
	return true;
}

bool writeBytesAtomically(const QString& path, const QByteArray& bytes, QString* errorOut)
{
	const QFileInfo info(path);
	if (!QDir().mkpath(info.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create folder for extracted file.");
		}
		return false;
	}
	QSaveFile file(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not write extracted file to disk.");
		}
		return false;
	}
	if (!bytes.isEmpty() && file.write(bytes) != bytes.size())
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not finish writing extracted file to disk.");
		}
		return false;
	}
	if (!file.commit())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not save extracted file to disk.");
		}
		return false;
	}
	return true;
}

QString resolveMxmVersionString()
{
	const QString appVer = QCoreApplication::applicationVersion().trimmed();
	if (!appVer.isEmpty())
	{
		return appVer;
	}
	return ProjectSchema::schemaVersion();
}

} // namespace

bool ProjectPackageService::isPackageFile(const QString& filePath)
{
	return filePath.trimmed().endsWith(QString::fromLatin1(kPackageExtension), Qt::CaseInsensitive);
}

PackageExportResult ProjectPackageService::exportPackage(
	const QString& sourceProjectPath,
	const QByteArray& projectXml,
	const QString& outputPackagePath,
	const PackageExportOptions& options)
{
	PackageExportResult result;
	if (outputPackagePath.trimmed().isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please choose a destination file for the project package.");
		return result;
	}

	QString finalPackagePath = outputPackagePath.trimmed();
	if (!isPackageFile(finalPackagePath))
	{
		finalPackagePath += QString::fromLatin1(kPackageExtension);
	}

	QByteArray xmlToPack = projectXml;
	if (xmlToPack.isEmpty() && !sourceProjectPath.isEmpty())
	{
		readAllBytes(sourceProjectPath, xmlToPack);
	}
	if (xmlToPack.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not read project data to create the package.");
		return result;
	}

	QString projectName;
	if (!sourceProjectPath.isEmpty())
	{
		projectName = QFileInfo(sourceProjectPath).completeBaseName();
	}
	if (projectName.isEmpty())
	{
		projectName = QFileInfo(finalPackagePath).completeBaseName();
	}
	projectName = sanitizeProjectBaseName(projectName);

	QTemporaryDir stagingDir;
	if (!stagingDir.isValid())
	{
		result.userErrorMessage = QStringLiteral("Could not create a temporary staging folder for packaging.");
		return result;
	}

	DataFile dataFile(xmlToPack);
	if (dataFile.documentElement().isNull())
	{
		result.userErrorMessage = QStringLiteral("The project data could not be parsed for packaging.");
		return result;
	}

	const QString stagedProjectPath = QDir(stagingDir.path()).filePath(QString::fromLatin1(kProjectEntryName));
	AssetCollectionOptions collectOpts;
	collectOpts.resourcesSubdir = QStringLiteral("resources");
	collectOpts.rewriteXmlReferences = true;
	collectOpts.overwriteExisting = true;
	collectOpts.includeNestedResources = options.includeNestedResources;
	collectOpts.writeManifestFile = true;

	const AssetCollectionResult collected = ProjectAssetService::collectProjectAssets(
		dataFile,
		sourceProjectPath,
		stagedProjectPath,
		collectOpts);
	if (!collected.success)
	{
		result.userErrorMessage = collected.errorMessage.isEmpty()
			? QStringLiteral("Could not collect project resources for packaging.")
			: collected.errorMessage;
		return result;
	}

	result.warnings = collected.warnings;
	result.assetCount = static_cast<int>(collected.manifest.entries.size());
	result.missingAssetCount = collected.missingCount;
	result.opaquePluginCount = collected.opaqueSkippedCount;

	std::vector<ZipWriteEntry> zipEntries;

	QByteArray collectedProjectXml;
	if (!readAllBytes(collected.projectOutputPath, collectedProjectXml))
	{
		result.userErrorMessage = QStringLiteral("Could not read staged project data for packaging.");
		return result;
	}
	zipEntries.push_back({QString::fromLatin1(kProjectEntryName), std::move(collectedProjectXml)});
	zipEntries.push_back({QString::fromLatin1(kAssetManifestEntryName), collected.manifest.toJson()});

	// Pack all collected resources from staging directory.
	const QDir resourcesDir(QDir(stagingDir.path()).filePath(QStringLiteral("resources")));
	if (resourcesDir.exists())
	{
		QDirIterator it(resourcesDir.path(),
			QDir::Files | QDir::NoDotAndDotDot,
			QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString absPath = it.next();
			QString relPath = resourcesDir.relativeFilePath(absPath);
			relPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
			QByteArray bytes;
			if (!readAllBytes(absPath, bytes))
			{
				result.userErrorMessage = QStringLiteral("Could not read a collected resource while building the package.");
				return result;
			}
			zipEntries.push_back({QString::fromLatin1(kResourcesPrefix) + relPath, std::move(bytes)});
		}
	}

	// Optionally pack Project History store (excluding *.sqlite* and *.lock).
	bool historyIncluded = false;
	if (options.includeHistory && !sourceProjectPath.isEmpty())
	{
		const QString historyPath = ProjectHistoryService::repositoryPathForProject(sourceProjectPath);
		const QDir historyDir(historyPath);
		if (historyDir.exists())
		{
			QDirIterator it(historyDir.path(),
				QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
				QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString absPath = it.next();
				const QFileInfo fi(absPath);
				if (shouldExcludeHistoryFile(fi.fileName()))
				{
					continue;
				}
				QString relPath = historyDir.relativeFilePath(absPath);
				relPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
				if (!isSafeArchivePath(relPath))
				{
					continue;
				}
				QByteArray bytes;
				if (!readAllBytes(absPath, bytes))
				{
					result.warnings.append(QStringLiteral("Skipped unreadable history file during packaging."));
					continue;
				}
				zipEntries.push_back({QString::fromLatin1(kHistoryPrefix) + relPath, std::move(bytes)});
				historyIncluded = true;
			}
		}
	}

	QJsonObject manifestObj;
	manifestObj.insert(QStringLiteral("format"), QString::fromLatin1(kPackageFormatTag));
	manifestObj.insert(QStringLiteral("formatVersion"), static_cast<qint64>(ProjectSchema::formatVersion()));
	manifestObj.insert(QStringLiteral("mxmVersion"), resolveMxmVersionString());
	manifestObj.insert(QStringLiteral("projectName"), projectName);
	manifestObj.insert(QStringLiteral("assetCount"), result.assetCount);
	manifestObj.insert(QStringLiteral("missingAssetCount"), result.missingAssetCount);
	manifestObj.insert(QStringLiteral("opaquePluginCount"), result.opaquePluginCount);
	manifestObj.insert(QStringLiteral("includesHistory"), historyIncluded);
	manifestObj.insert(QStringLiteral("createdAtMs"), QDateTime::currentMSecsSinceEpoch());
	zipEntries.push_back({
		QString::fromLatin1(kPackageManifestEntryName),
		QJsonDocument(manifestObj).toJson(QJsonDocument::Indented)
	});

	QString zipError;
	if (!writeZipAtomically(finalPackagePath, zipEntries, &zipError))
	{
		result.userErrorMessage = zipError;
		return result;
	}

	result.success = true;
	result.packagePath = finalPackagePath;
	result.historyIncluded = historyIncluded;
	return result;
}

PackageInspectResult ProjectPackageService::inspectPackage(const QString& packagePath)
{
	PackageInspectResult result;
	QByteArray archiveBytes;
	if (!readAllBytes(packagePath, archiveBytes))
	{
		result.userErrorMessage = QStringLiteral("Could not open the selected project package.");
		return result;
	}

	std::vector<ZipCentralRecord> records;
	QString err;
	if (!readZipDirectory(archiveBytes, records, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	const ZipCentralRecord* manifestRec = nullptr;
	bool sawHistoryEntry = false;
	for (const ZipCentralRecord& rec : records)
	{
		result.entryPaths.append(rec.name);
		if (rec.name == QLatin1String(kPackageManifestEntryName))
		{
			manifestRec = &rec;
		}
		if (rec.name.startsWith(QLatin1String(kHistoryPrefix)))
		{
			sawHistoryEntry = true;
		}
	}

	if (!manifestRec)
	{
		result.userErrorMessage = QStringLiteral("This package is missing its package manifest.");
		return result;
	}

	QByteArray manifestBytes;
	if (!readZipEntryData(archiveBytes, *manifestRec, manifestBytes, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	const QJsonDocument doc = QJsonDocument::fromJson(manifestBytes);
	if (!doc.isObject())
	{
		result.userErrorMessage = QStringLiteral("The package manifest could not be read.");
		return result;
	}

	const QJsonObject obj = doc.object();
	const QString format = obj.value(QStringLiteral("format")).toString();
	if (format != QLatin1String(kPackageFormatTag))
	{
		result.userErrorMessage = QStringLiteral("This file is not a recognized MXM project package.");
		return result;
	}

	result.projectName = obj.value(QStringLiteral("projectName")).toString();
	result.mxmVersion = obj.value(QStringLiteral("mxmVersion")).toString();
	result.formatVersion = static_cast<unsigned int>(obj.value(QStringLiteral("formatVersion")).toInteger(0));
	result.assetCount = obj.value(QStringLiteral("assetCount")).toInt(0);
	result.missingAssetCount = obj.value(QStringLiteral("missingAssetCount")).toInt(0);
	result.opaquePluginCount = obj.value(QStringLiteral("opaquePluginCount")).toInt(0);
	result.includesHistory = obj.value(QStringLiteral("includesHistory")).toBool(false) || sawHistoryEntry;
	result.success = true;
	return result;
}

PackageImportResult ProjectPackageService::importPackage(
	const QString& packagePath,
	const QString& destinationDir)
{
	PackageImportResult result;
	if (destinationDir.trimmed().isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please choose a destination folder for importing the package.");
		return result;
	}

	QByteArray archiveBytes;
	if (!readAllBytes(packagePath, archiveBytes))
	{
		result.userErrorMessage = QStringLiteral("Could not open the selected project package.");
		return result;
	}

	std::vector<ZipCentralRecord> records;
	QString err;
	if (!readZipDirectory(archiveBytes, records, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	const ZipCentralRecord* projectRec = nullptr;
	const ZipCentralRecord* manifestRec = nullptr;
	const ZipCentralRecord* assetManifestRec = nullptr;
	std::vector<const ZipCentralRecord*> resourceRecs;
	std::vector<const ZipCentralRecord*> historyRecs;

	for (const ZipCentralRecord& rec : records)
	{
		if (rec.name.endsWith(QLatin1Char('/')))
		{
			continue; // Directory placeholder entry.
		}
		if (rec.name == QLatin1String(kProjectEntryName))
		{
			projectRec = &rec;
		}
		else if (rec.name == QLatin1String(kPackageManifestEntryName))
		{
			manifestRec = &rec;
		}
		else if (rec.name == QLatin1String(kAssetManifestEntryName))
		{
			assetManifestRec = &rec;
		}
		else if (rec.name.startsWith(QLatin1String(kResourcesPrefix)))
		{
			resourceRecs.push_back(&rec);
		}
		else if (rec.name.startsWith(QLatin1String(kHistoryPrefix)))
		{
			historyRecs.push_back(&rec);
		}
	}

	if (!projectRec)
	{
		result.userErrorMessage = QStringLiteral("This package does not contain a project file.");
		return result;
	}

	QString projectName = QStringLiteral("project");
	if (manifestRec)
	{
		QByteArray manifestBytes;
		if (!readZipEntryData(archiveBytes, *manifestRec, manifestBytes, &err))
		{
			result.userErrorMessage = err;
			return result;
		}
		const QJsonDocument doc = QJsonDocument::fromJson(manifestBytes);
		if (doc.isObject())
		{
			const QString rawName = doc.object().value(QStringLiteral("projectName")).toString();
			if (!rawName.isEmpty())
			{
				projectName = sanitizeProjectBaseName(rawName);
			}
			result.assetCount = doc.object().value(QStringLiteral("assetCount")).toInt(0);
		}
	}

	const QString absDestDir = QDir::cleanPath(QFileInfo(destinationDir.trimmed()).absoluteFilePath());
	const bool destExisted = QDir(absDestDir).exists();
	if (!QDir().mkpath(absDestDir))
	{
		result.userErrorMessage = QStringLiteral("Could not create the destination folder.");
		return result;
	}

	QStringList createdFiles;
	auto rollback = [&]()
	{
		for (const QString& path : createdFiles)
		{
			QFile::remove(path);
		}
		if (!destExisted)
		{
			QDir(absDestDir).removeRecursively();
		}
	};

	const QString extractedProjectPath = QDir(absDestDir).filePath(projectName + QStringLiteral(".mmp"));
	if (!isPathWithinDirectory(extractedProjectPath, absDestDir))
	{
		rollback();
		result.userErrorMessage = QStringLiteral("The package project name is not safe to extract.");
		return result;
	}

	QByteArray projectBytes;
	if (!readZipEntryData(archiveBytes, *projectRec, projectBytes, &err)
		|| !writeBytesAtomically(extractedProjectPath, projectBytes, &err))
	{
		rollback();
		result.userErrorMessage = err;
		return result;
	}
	createdFiles.append(extractedProjectPath);

	for (const ZipCentralRecord* rec : resourceRecs)
	{
		const QString rel = rec->name.mid(static_cast<qsizetype>(std::strlen(kResourcesPrefix)));
		if (!isSafeArchivePath(rel))
		{
			rollback();
			result.userErrorMessage = QStringLiteral("This package contains an unsafe resource path and cannot be extracted.");
			return result;
		}
		const QString outPath = QDir(absDestDir).filePath(rec->name);
		if (!isPathWithinDirectory(outPath, absDestDir))
		{
			rollback();
			result.userErrorMessage = QStringLiteral("This package contains a resource path outside the destination folder.");
			return result;
		}
		QByteArray data;
		if (!readZipEntryData(archiveBytes, *rec, data, &err)
			|| !writeBytesAtomically(outPath, data, &err))
		{
			rollback();
			result.userErrorMessage = err;
			return result;
		}
		createdFiles.append(outPath);
	}

	if (assetManifestRec)
	{
		QByteArray assetManifestBytes;
		if (readZipEntryData(archiveBytes, *assetManifestRec, assetManifestBytes, nullptr))
		{
			const auto manifest = AssetManifest::fromJson(assetManifestBytes);
			if (manifest.has_value() && result.assetCount == 0)
			{
				result.assetCount = static_cast<int>(manifest->entries.size());
			}
		}
	}

	bool historyRestored = false;
	if (!historyRecs.empty())
	{
		QString storageErr;
		const ProjectStorageLocation storageLoc = ProjectStoragePaths::resolveForProject(
			extractedProjectPath, {}, &storageErr);
		if (!storageLoc.isValid())
		{
			rollback();
			result.userErrorMessage = storageErr.isEmpty()
				? QStringLiteral("Could not create the Project History folder for the imported project.")
				: storageErr;
			return result;
		}
		const QString targetHistoryDir = QDir::cleanPath(storageLoc.historyDir);
		if (!QDir().mkpath(targetHistoryDir))
		{
			rollback();
			result.userErrorMessage = ProjectStoragePaths::unwritableAppDataErrorMessage(targetHistoryDir);
			return result;
		}
		for (const ZipCentralRecord* rec : historyRecs)
		{
			const QString rel = rec->name.mid(static_cast<qsizetype>(std::strlen(kHistoryPrefix)));
			if (!isSafeArchivePath(rel))
			{
				rollback();
				result.userErrorMessage = QStringLiteral("This package contains an unsafe history path and cannot be extracted.");
				return result;
			}
			const QString outPath = QDir(targetHistoryDir).filePath(rel);
			if (!isPathWithinDirectory(outPath, targetHistoryDir))
			{
				rollback();
				result.userErrorMessage = QStringLiteral("This package contains a history path outside the destination folder.");
				return result;
			}
			QByteArray data;
			if (!readZipEntryData(archiveBytes, *rec, data, &err)
				|| !writeBytesAtomically(outPath, data, &err))
			{
				rollback();
				result.userErrorMessage = err;
				return result;
			}
			createdFiles.append(outPath);
			historyRestored = true;
		}
	}

	result.success = true;
	result.extractedProjectFilePath = extractedProjectPath;
	result.extractedDirectory = absDestDir;
	result.historyRestored = historyRestored;
	return result;
}

} // namespace mxm
