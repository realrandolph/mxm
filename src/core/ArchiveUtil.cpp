/*
 * ArchiveUtil.cpp - shared hardened ZIP and gzip utilities for MXM core services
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

#include "ArchiveUtil.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <zlib.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace mxm
{

namespace
{

constexpr std::uint32_t kZipLocalHeaderSig = 0x04034b50U;
constexpr std::uint32_t kZipCentralHeaderSig = 0x02014b50U;
constexpr std::uint32_t kZipEocdSig = 0x06054b50U;
constexpr std::uint16_t kZipVersionNeeded = 20U;
constexpr std::uint16_t kZipUtf8Flag = 0x0800U;
constexpr std::size_t kZipLocalHeaderSize = 30U;
constexpr std::size_t kZipCentralHeaderSize = 46U;
constexpr std::size_t kZipEocdSize = 22U;
constexpr std::size_t kZipMaxCommentLen = 65535U;
constexpr std::uint32_t kUnixFileTypeMask = 0170000U;
constexpr std::uint32_t kUnixSymlinkType = 0120000U;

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

bool inflateRawBytesBounded(
	const QByteArray& compressed,
	std::uint32_t expectedSize,
	qint64 maxOutputBytes,
	int maxCompressionRatio,
	QByteArray& output,
	QString* errorOut)
{
	output.clear();
	if (expectedSize == 0U && compressed.isEmpty())
	{
		return true;
	}

	if (maxOutputBytes > 0 && static_cast<qint64>(expectedSize) > maxOutputBytes)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Archive entry exceeds the maximum allowed uncompressed size.");
		}
		return false;
	}

	const qint64 effectiveCap = maxOutputBytes > 0
		? std::min<qint64>(static_cast<qint64>(expectedSize), maxOutputBytes)
		: static_cast<qint64>(expectedSize);

	const qint64 ratioCap = (maxCompressionRatio > 0 && compressed.size() > 0)
		? std::max<qint64>(1024LL, static_cast<qint64>(compressed.size()) * static_cast<qint64>(maxCompressionRatio))
		: effectiveCap;

	const qint64 hardCap = std::min(effectiveCap, ratioCap);

	z_stream stream{};
	stream.zalloc = Z_NULL;
	stream.zfree = Z_NULL;
	stream.opaque = Z_NULL;

	if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not initialize decompression stream.");
		}
		return false;
	}

	stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.constData()));
	stream.avail_in = static_cast<uInt>(compressed.size());

	constexpr std::size_t kChunkSize = 65536U;
	output.reserve(static_cast<qsizetype>(std::min<qint64>(hardCap, 16LL * 1024LL * 1024LL)));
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
				const qint64 newSize = static_cast<qint64>(output.size()) + static_cast<qint64>(produced);
				if (newSize > hardCap)
				{
					inflateEnd(&stream);
					output.clear();
					if (errorOut)
					{
						*errorOut = QStringLiteral("Archive entry exceeded safe decompression limits.");
					}
					return false;
				}
				output.append(chunk, static_cast<qsizetype>(produced));
			}
		}
		else
		{
			inflateEnd(&stream);
			output.clear();
			if (errorOut)
			{
				*errorOut = QStringLiteral("Could not decompress a file inside the archive.");
			}
			return false;
		}
	}
	while (rc != Z_STREAM_END);

	inflateEnd(&stream);
	if (static_cast<std::uint64_t>(output.size()) != static_cast<std::uint64_t>(expectedSize))
	{
		output.clear();
		if (errorOut)
		{
			*errorOut = QStringLiteral("Decompressed archive entry size does not match its header.");
		}
		return false;
	}
	return true;
}

bool isAlreadyCompressedExtension(const QString& archivePath)
{
	const QString lower = archivePath.toLower();
	return lower.endsWith(QStringLiteral(".flac"))
		|| lower.endsWith(QStringLiteral(".ogg"))
		|| lower.endsWith(QStringLiteral(".mp3"))
		|| lower.endsWith(QStringLiteral(".m4a"))
		|| lower.endsWith(QStringLiteral(".opus"))
		|| lower.endsWith(QStringLiteral(".aac"));
}

bool isGzipMagic(const QByteArray& input)
{
	return input.size() >= 2
		&& static_cast<unsigned char>(input[0]) == 0x1FU
		&& static_cast<unsigned char>(input[1]) == 0x8BU;
}

} // namespace

quint32 ArchiveUtil::computeCrc32(const QByteArray& data)
{
	uLong crc = crc32(0L, Z_NULL, 0);
	if (!data.isEmpty())
	{
		crc = crc32(crc,
			reinterpret_cast<const Bytef*>(data.constData()),
			static_cast<uInt>(data.size()));
	}
	return static_cast<quint32>(crc);
}

bool ArchiveUtil::isSafeRelativeArchivePath(const QString& path)
{
	if (path.isEmpty())
	{
		return false;
	}
	if (path.contains(QChar('\0')))
	{
		return false;
	}
	if (path.contains(QLatin1Char('\\')))
	{
		return false;
	}
	if (path.startsWith(QLatin1Char('/')))
	{
		return false;
	}
	if (path.size() >= 2 && path[0].isLetter() && path[1] == QLatin1Char(':'))
	{
		return false;
	}
	const QStringList parts = path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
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

bool ArchiveUtil::isPathWithinDirectory(const QString& candidatePath, const QString& baseDirPath)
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

bool ArchiveUtil::writeZipAtomically(
	const QString& targetPath,
	const std::vector<ZipWriteEntry>& entries,
	QString* errorOut)
{
	const QFileInfo outInfo(targetPath);
	if (!QDir().mkpath(outInfo.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create the destination folder for the archive.");
		}
		return false;
	}

	QSaveFile file(targetPath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open the archive file for writing.");
		}
		return false;
	}

	if (entries.size() > 65535U)
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("This archive contains too many entries for the ZIP32 format.");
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
		QString normalizedName = entry.archivePath;
		normalizedName.replace(QLatin1Char('\\'), QLatin1Char('/'));
		if (!isSafeRelativeArchivePath(normalizedName))
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("An unsafe file path was encountered while creating the archive.");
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
				*errorOut = QStringLiteral("A file exceeds the supported archive entry size limit.");
			}
			return false;
		}

		const std::uint32_t crc = computeCrc32(entry.data);
		const std::uint32_t uncompressedSize = static_cast<std::uint32_t>(entry.data.size());

		std::uint16_t method = kMethodStored;
		QByteArray payload = entry.data;
		if (!entry.data.isEmpty() && !isAlreadyCompressedExtension(normalizedName))
		{
			QByteArray deflated;
			if (deflateRawBytes(entry.data, deflated)
				&& deflated.size() < entry.data.size())
			{
				method = kMethodDeflated;
				payload = std::move(deflated);
			}
		}

		const std::uint32_t compressedSize = static_cast<std::uint32_t>(payload.size());
		if (currentOffset > kMaxZip32)
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("This archive exceeds the supported size limit.");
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
		appendLe16(localHeader, 0U);
		appendLe16(localHeader, 0x0021U);
		appendLe32(localHeader, crc);
		appendLe32(localHeader, compressedSize);
		appendLe32(localHeader, uncompressedSize);
		appendLe16(localHeader, static_cast<std::uint16_t>(nameUtf8.size()));
		appendLe16(localHeader, 0U);
		localHeader.append(nameUtf8);

		if (file.write(localHeader) != localHeader.size()
			|| (!payload.isEmpty() && file.write(payload) != payload.size()))
		{
			file.cancelWriting();
			if (errorOut)
			{
				*errorOut = QStringLiteral("Could not write archive data to disk.");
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
		appendLe16(centralDir, kZipVersionNeeded);
		appendLe16(centralDir, kZipVersionNeeded);
		appendLe16(centralDir, kZipUtf8Flag);
		appendLe16(centralDir, meta.method);
		appendLe16(centralDir, 0U);
		appendLe16(centralDir, 0x0021U);
		appendLe32(centralDir, meta.crc);
		appendLe32(centralDir, meta.compressedSize);
		appendLe32(centralDir, meta.uncompressedSize);
		appendLe16(centralDir, static_cast<std::uint16_t>(meta.nameUtf8.size()));
		appendLe16(centralDir, 0U);
		appendLe16(centralDir, 0U);
		appendLe16(centralDir, 0U);
		appendLe16(centralDir, 0U);
		appendLe32(centralDir, 0U);
		appendLe32(centralDir, meta.localOffset);
		centralDir.append(meta.nameUtf8);
	}

	if (centralDirOffset > kMaxZip32 || static_cast<std::uint64_t>(centralDir.size()) > kMaxZip32)
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("This archive exceeds the supported size limit.");
		}
		return false;
	}

	QByteArray eocd;
	eocd.reserve(static_cast<qsizetype>(kZipEocdSize));
	appendLe32(eocd, kZipEocdSig);
	appendLe16(eocd, 0U);
	appendLe16(eocd, 0U);
	appendLe16(eocd, static_cast<std::uint16_t>(metas.size()));
	appendLe16(eocd, static_cast<std::uint16_t>(metas.size()));
	appendLe32(eocd, static_cast<std::uint32_t>(centralDir.size()));
	appendLe32(eocd, static_cast<std::uint32_t>(centralDirOffset));
	appendLe16(eocd, 0U);

	if (file.write(centralDir) != centralDir.size()
		|| file.write(eocd) != eocd.size()
		|| !file.commit())
	{
		file.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not finalize the archive file on disk.");
		}
		return false;
	}
	return true;
}

bool ArchiveUtil::listZipEntries(
	const QString& zipPath,
	QVector<ZipEntryInfo>& entriesOut,
	const ArchiveLimits& limits,
	QString* errorOut)
{
	entriesOut.clear();
	QFile f(zipPath);
	if (!f.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open file: %1").arg(zipPath);
		}
		return false;
	}

	const qint64 fileSize = f.size();
	if (fileSize < static_cast<qint64>(kZipEocdSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This file is not a valid ZIP archive.");
		}
		return false;
	}

	const qint64 tailLen = std::min<qint64>(fileSize, static_cast<qint64>(kZipEocdSize + kZipMaxCommentLen));
	const qint64 tailOffset = fileSize - tailLen;
	if (!f.seek(tailOffset))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not read ZIP archive trailer.");
		}
		return false;
	}
	const QByteArray tailBytes = f.read(tailLen);
	if (tailBytes.size() != tailLen)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not read ZIP archive trailer.");
		}
		return false;
	}

	const auto* tailBase = reinterpret_cast<const unsigned char*>(tailBytes.constData());
	const auto tailSize = static_cast<std::size_t>(tailBytes.size());

	bool foundEocd = false;
	std::size_t eocdInTail = 0U;
	for (std::size_t offset = tailSize - kZipEocdSize; ; --offset)
	{
		if (readLe32(tailBase + offset) == kZipEocdSig)
		{
			const std::uint16_t commentLen = readLe16(tailBase + offset + 20U);
			if (offset + kZipEocdSize + commentLen == tailSize)
			{
				eocdInTail = offset;
				foundEocd = true;
				break;
			}
		}
		if (offset == 0U)
		{
			break;
		}
	}

	if (!foundEocd)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This file is not a valid ZIP archive.");
		}
		return false;
	}

	const qint64 eocdPos = tailOffset + static_cast<qint64>(eocdInTail);
	const std::uint16_t entryCount = readLe16(tailBase + eocdInTail + 10U);
	const std::uint32_t cdSize = readLe32(tailBase + eocdInTail + 12U);
	const std::uint32_t cdOffset = readLe32(tailBase + eocdInTail + 16U);

	if (limits.maxEntries > 0 && static_cast<int>(entryCount) > limits.maxEntries)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This archive contains more entries than allowed (%1 max).")
				.arg(limits.maxEntries);
		}
		return false;
	}

	if (static_cast<std::uint64_t>(cdOffset) + static_cast<std::uint64_t>(cdSize) > static_cast<std::uint64_t>(eocdPos))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The archive index appears to be damaged.");
		}
		return false;
	}

	if (!f.seek(static_cast<qint64>(cdOffset)))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not seek to ZIP central directory.");
		}
		return false;
	}
	const QByteArray cdBytes = f.read(static_cast<qint64>(cdSize));
	if (cdBytes.size() != static_cast<qsizetype>(cdSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The archive index is incomplete or damaged.");
		}
		return false;
	}

	const auto* base = reinterpret_cast<const unsigned char*>(cdBytes.constData());
	const std::size_t cdEnd = static_cast<std::size_t>(cdBytes.size());
	std::size_t cursor = 0U;
	entriesOut.reserve(entryCount);

	qint64 totalUncompressed = 0;

	for (std::uint16_t i = 0U; i < entryCount; ++i)
	{
		if (cursor + kZipCentralHeaderSize > cdEnd)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The archive index is incomplete or damaged.");
			}
			entriesOut.clear();
			return false;
		}
		if (readLe32(base + cursor) != kZipCentralHeaderSig)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The archive index contains invalid records.");
			}
			entriesOut.clear();
			return false;
		}

		const std::uint16_t method = readLe16(base + cursor + 10U);
		const std::uint32_t crc = readLe32(base + cursor + 16U);
		const std::uint32_t compSize = readLe32(base + cursor + 20U);
		const std::uint32_t uncompSize = readLe32(base + cursor + 24U);
		const std::uint16_t nameLen = readLe16(base + cursor + 28U);
		const std::uint16_t extraLen = readLe16(base + cursor + 30U);
		const std::uint16_t commentLen = readLe16(base + cursor + 32U);
		const std::uint32_t externalAttr = readLe32(base + cursor + 38U);
		const std::uint32_t localOffset = readLe32(base + cursor + 42U);

		const std::size_t totalRecordSize = kZipCentralHeaderSize + nameLen + extraLen + commentLen;
		if (cursor + totalRecordSize > cdEnd)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The archive index contains a truncated entry.");
			}
			entriesOut.clear();
			return false;
		}

		const QString entryName = QString::fromUtf8(
			reinterpret_cast<const char*>(base + cursor + kZipCentralHeaderSize),
			static_cast<qsizetype>(nameLen));

		if (!isSafeRelativeArchivePath(entryName))
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("This archive contains an unsafe file path and cannot be opened: %1")
					.arg(entryName);
			}
			entriesOut.clear();
			return false;
		}

		const bool isSymlink = (((externalAttr >> 16) & kUnixFileTypeMask) == kUnixSymlinkType);
		if (isSymlink && limits.rejectSymlinks)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("This archive contains a symbolic link entry and cannot be opened: %1")
					.arg(entryName);
			}
			entriesOut.clear();
			return false;
		}

		if (limits.maxSingleFileBytes > 0 && static_cast<qint64>(uncompSize) > limits.maxSingleFileBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Archive entry '%1' exceeds the maximum allowed size.")
					.arg(entryName);
			}
			entriesOut.clear();
			return false;
		}

		if (limits.maxCompressionRatio > 0 && compSize > 0U && uncompSize > 1024U)
		{
			const qint64 ratio = static_cast<qint64>(uncompSize) / static_cast<qint64>(compSize);
			if (ratio > limits.maxCompressionRatio)
			{
				if (errorOut)
				{
					*errorOut = QStringLiteral("Archive entry '%1' has an unsafe compression ratio.")
						.arg(entryName);
				}
				entriesOut.clear();
				return false;
			}
		}

		totalUncompressed += static_cast<qint64>(uncompSize);
		if (limits.maxTotalUncompressedBytes > 0 && totalUncompressed > limits.maxTotalUncompressedBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Total uncompressed size of this archive exceeds the safety limit.");
			}
			entriesOut.clear();
			return false;
		}

		ZipEntryInfo info;
		info.archivePath = entryName;
		info.uncompressedSize = uncompSize;
		info.compressedSize = compSize;
		info.method = method;
		info.isSymlink = isSymlink;
		info.isDirectory = entryName.endsWith(QLatin1Char('/'));
		info.crc = crc;
		info.localHeaderOffset = localOffset;
		info.externalAttr = externalAttr;
		entriesOut.push_back(std::move(info));

		cursor += totalRecordSize;
	}

	return true;
}

bool ArchiveUtil::listZipEntriesFromBytes(
	const QByteArray& archiveBytes,
	QVector<ZipEntryInfo>& entriesOut,
	const ArchiveLimits& limits,
	QString* errorOut)
{
	entriesOut.clear();
	const auto fileSize = static_cast<std::size_t>(archiveBytes.size());
	if (fileSize < kZipEocdSize)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This file is not a valid ZIP archive.");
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
			*errorOut = QStringLiteral("This file is not a valid ZIP archive.");
		}
		return false;
	}

	const std::uint16_t entryCount = readLe16(base + eocdPos + 10U);
	const std::uint32_t cdSize = readLe32(base + eocdPos + 12U);
	const std::uint32_t cdOffset = readLe32(base + eocdPos + 16U);

	if (limits.maxEntries > 0 && static_cast<int>(entryCount) > limits.maxEntries)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This archive contains more entries than allowed (%1 max).")
				.arg(limits.maxEntries);
		}
		return false;
	}

	if (static_cast<std::uint64_t>(cdOffset) + static_cast<std::uint64_t>(cdSize) > static_cast<std::uint64_t>(eocdPos))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The archive index appears to be damaged.");
		}
		return false;
	}

	std::size_t cursor = static_cast<std::size_t>(cdOffset);
	const std::size_t cdEnd = cursor + static_cast<std::size_t>(cdSize);
	entriesOut.reserve(entryCount);

	qint64 totalUncompressed = 0;

	for (std::uint16_t i = 0U; i < entryCount; ++i)
	{
		if (cursor + kZipCentralHeaderSize > cdEnd)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The archive index is incomplete or damaged.");
			}
			entriesOut.clear();
			return false;
		}
		if (readLe32(base + cursor) != kZipCentralHeaderSig)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The archive index contains invalid records.");
			}
			entriesOut.clear();
			return false;
		}

		const std::uint16_t method = readLe16(base + cursor + 10U);
		const std::uint32_t crc = readLe32(base + cursor + 16U);
		const std::uint32_t compSize = readLe32(base + cursor + 20U);
		const std::uint32_t uncompSize = readLe32(base + cursor + 24U);
		const std::uint16_t nameLen = readLe16(base + cursor + 28U);
		const std::uint16_t extraLen = readLe16(base + cursor + 30U);
		const std::uint16_t commentLen = readLe16(base + cursor + 32U);
		const std::uint32_t externalAttr = readLe32(base + cursor + 38U);
		const std::uint32_t localOffset = readLe32(base + cursor + 42U);

		const std::size_t totalRecordSize = kZipCentralHeaderSize + nameLen + extraLen + commentLen;
		if (cursor + totalRecordSize > cdEnd)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("The archive index contains a truncated entry.");
			}
			entriesOut.clear();
			return false;
		}

		const QString entryName = QString::fromUtf8(
			reinterpret_cast<const char*>(base + cursor + kZipCentralHeaderSize),
			static_cast<qsizetype>(nameLen));

		if (!isSafeRelativeArchivePath(entryName))
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("This archive contains an unsafe file path and cannot be opened: %1")
					.arg(entryName);
			}
			entriesOut.clear();
			return false;
		}

		const bool isSymlink = (((externalAttr >> 16) & kUnixFileTypeMask) == kUnixSymlinkType);
		if (isSymlink && limits.rejectSymlinks)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("This archive contains a symbolic link entry and cannot be opened: %1")
					.arg(entryName);
			}
			entriesOut.clear();
			return false;
		}

		if (limits.maxSingleFileBytes > 0 && static_cast<qint64>(uncompSize) > limits.maxSingleFileBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Archive entry '%1' exceeds the maximum allowed size.")
					.arg(entryName);
			}
			entriesOut.clear();
			return false;
		}

		if (limits.maxCompressionRatio > 0 && compSize > 0U && uncompSize > 1024U)
		{
			const qint64 ratio = static_cast<qint64>(uncompSize) / static_cast<qint64>(compSize);
			if (ratio > limits.maxCompressionRatio)
			{
				if (errorOut)
				{
					*errorOut = QStringLiteral("Archive entry '%1' has an unsafe compression ratio.")
						.arg(entryName);
				}
				entriesOut.clear();
				return false;
			}
		}

		totalUncompressed += static_cast<qint64>(uncompSize);
		if (limits.maxTotalUncompressedBytes > 0 && totalUncompressed > limits.maxTotalUncompressedBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Total uncompressed size of this archive exceeds the safety limit.");
			}
			entriesOut.clear();
			return false;
		}

		ZipEntryInfo info;
		info.archivePath = entryName;
		info.uncompressedSize = uncompSize;
		info.compressedSize = compSize;
		info.method = method;
		info.isSymlink = isSymlink;
		info.isDirectory = entryName.endsWith(QLatin1Char('/'));
		info.crc = crc;
		info.localHeaderOffset = localOffset;
		info.externalAttr = externalAttr;
		entriesOut.push_back(std::move(info));

		cursor += totalRecordSize;
	}

	return true;
}

bool ArchiveUtil::readZipEntryFromBytes(
	const QByteArray& archiveBytes,
	const ZipEntryInfo& info,
	QByteArray& dataOut,
	const ArchiveLimits& limits,
	QString* errorOut)
{
	dataOut.clear();
	if (info.isSymlink && limits.rejectSymlinks)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Refusing to extract symbolic link entry.");
		}
		return false;
	}

	const auto fileSize = static_cast<std::size_t>(archiveBytes.size());
	const auto localOffset = static_cast<std::size_t>(info.localHeaderOffset);
	if (localOffset + kZipLocalHeaderSize > fileSize)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file entry inside the archive is damaged.");
		}
		return false;
	}

	const auto* base = reinterpret_cast<const unsigned char*>(archiveBytes.constData());
	if (readLe32(base + localOffset) != kZipLocalHeaderSig)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file header inside the archive is invalid.");
		}
		return false;
	}

	const std::uint16_t localNameLen = readLe16(base + localOffset + 26U);
	const std::uint16_t localExtraLen = readLe16(base + localOffset + 28U);
	const std::uint64_t dataStart = static_cast<std::uint64_t>(localOffset)
		+ kZipLocalHeaderSize + localNameLen + localExtraLen;
	if (dataStart + static_cast<std::uint64_t>(info.compressedSize) > static_cast<std::uint64_t>(fileSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the archive appears to be truncated.");
		}
		return false;
	}

	const QByteArray compressed = archiveBytes.mid(
		static_cast<qsizetype>(dataStart),
		static_cast<qsizetype>(info.compressedSize));

	if (info.method == kMethodStored)
	{
		if (static_cast<std::uint32_t>(compressed.size()) != info.uncompressedSize)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("A stored file inside the archive has an unexpected size.");
			}
			return false;
		}
		if (limits.maxSingleFileBytes > 0 && static_cast<qint64>(compressed.size()) > limits.maxSingleFileBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Archive entry exceeds the maximum allowed size.");
			}
			return false;
		}
		dataOut = compressed;
	}
	else if (info.method == kMethodDeflated)
	{
		if (!inflateRawBytesBounded(
			compressed,
			info.uncompressedSize,
			limits.maxSingleFileBytes,
			limits.maxCompressionRatio,
			dataOut,
			errorOut))
		{
			return false;
		}
	}
	else
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This archive uses an unsupported compression format.");
		}
		return false;
	}

	if (computeCrc32(dataOut) != info.crc)
	{
		dataOut.clear();
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the archive failed its integrity check.");
		}
		return false;
	}

	return true;
}

bool ArchiveUtil::readZipEntryFromFile(
	const QString& zipPath,
	const ZipEntryInfo& info,
	QByteArray& dataOut,
	const ArchiveLimits& limits,
	QString* errorOut)
{
	dataOut.clear();
	if (info.isSymlink && limits.rejectSymlinks)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Refusing to extract symbolic link entry.");
		}
		return false;
	}

	QFile f(zipPath);
	if (!f.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open file: %1").arg(zipPath);
		}
		return false;
	}

	const qint64 fileSize = f.size();
	const qint64 localOffset = static_cast<qint64>(info.localHeaderOffset);
	if (localOffset < 0 || localOffset + static_cast<qint64>(kZipLocalHeaderSize) > fileSize)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file entry inside the archive is damaged.");
		}
		return false;
	}

	if (!f.seek(localOffset))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not seek to archive entry.");
		}
		return false;
	}

	const QByteArray localHeader = f.read(static_cast<qint64>(kZipLocalHeaderSize));
	if (localHeader.size() != static_cast<qsizetype>(kZipLocalHeaderSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file header inside the archive is truncated.");
		}
		return false;
	}

	const auto* headerPtr = reinterpret_cast<const unsigned char*>(localHeader.constData());
	if (readLe32(headerPtr) != kZipLocalHeaderSig)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file header inside the archive is invalid.");
		}
		return false;
	}

	const std::uint16_t localNameLen = readLe16(headerPtr + 26U);
	const std::uint16_t localExtraLen = readLe16(headerPtr + 28U);
	const std::uint64_t dataStart = static_cast<std::uint64_t>(localOffset)
		+ kZipLocalHeaderSize + localNameLen + localExtraLen;
	if (dataStart + static_cast<std::uint64_t>(info.compressedSize) > static_cast<std::uint64_t>(fileSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the archive appears to be truncated.");
		}
		return false;
	}

	if (!f.seek(static_cast<qint64>(dataStart)))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not seek to archive entry payload.");
		}
		return false;
	}

	const QByteArray compressed = f.read(static_cast<qint64>(info.compressedSize));
	if (compressed.size() != static_cast<qsizetype>(info.compressedSize))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the archive appears to be truncated.");
		}
		return false;
	}

	if (info.method == kMethodStored)
	{
		if (static_cast<std::uint32_t>(compressed.size()) != info.uncompressedSize)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("A stored file inside the archive has an unexpected size.");
			}
			return false;
		}
		if (limits.maxSingleFileBytes > 0 && static_cast<qint64>(compressed.size()) > limits.maxSingleFileBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Archive entry exceeds the maximum allowed size.");
			}
			return false;
		}
		dataOut = compressed;
	}
	else if (info.method == kMethodDeflated)
	{
		if (!inflateRawBytesBounded(
			compressed,
			info.uncompressedSize,
			limits.maxSingleFileBytes,
			limits.maxCompressionRatio,
			dataOut,
			errorOut))
		{
			return false;
		}
	}
	else
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("This archive uses an unsupported compression format.");
		}
		return false;
	}

	if (computeCrc32(dataOut) != info.crc)
	{
		dataOut.clear();
		if (errorOut)
		{
			*errorOut = QStringLiteral("A file inside the archive failed its integrity check.");
		}
		return false;
	}

	return true;
}

bool ArchiveUtil::readZipEntry(
	const QString& zipPath,
	const QString& archivePath,
	QByteArray& dataOut,
	const ArchiveLimits& limits,
	QString* errorOut)
{
	dataOut.clear();
	QVector<ZipEntryInfo> entries;
	if (!listZipEntries(zipPath, entries, limits, errorOut))
	{
		return false;
	}
	for (const ZipEntryInfo& info : entries)
	{
		if (info.archivePath == archivePath)
		{
			return readZipEntryFromFile(zipPath, info, dataOut, limits, errorOut);
		}
	}
	if (errorOut)
	{
		*errorOut = QStringLiteral("Archive entry not found: %1").arg(archivePath);
	}
	return false;
}

bool ArchiveUtil::readZipAllEntries(
	const QString& zipPath,
	std::map<QString, QByteArray>& entriesOut,
	const ArchiveLimits& limits,
	QString* errorOut)
{
	entriesOut.clear();
	QByteArray archiveBytes;
	if (!readAllBytes(zipPath, archiveBytes, errorOut))
	{
		return false;
	}
	QVector<ZipEntryInfo> entries;
	if (!listZipEntriesFromBytes(archiveBytes, entries, limits, errorOut))
	{
		return false;
	}
	qint64 totalRead = 0;
	for (const ZipEntryInfo& info : entries)
	{
		if (info.isDirectory)
		{
			continue;
		}
		QByteArray data;
		if (!readZipEntryFromBytes(archiveBytes, info, data, limits, errorOut))
		{
			entriesOut.clear();
			return false;
		}
		totalRead += static_cast<qint64>(data.size());
		if (limits.maxTotalUncompressedBytes > 0 && totalRead > limits.maxTotalUncompressedBytes)
		{
			entriesOut.clear();
			if (errorOut)
			{
				*errorOut = QStringLiteral("Total extracted size exceeds the safety limit.");
			}
			return false;
		}
		entriesOut[info.archivePath] = std::move(data);
	}
	return true;
}

bool ArchiveUtil::gzipDecompressBounded(
	const QByteArray& input,
	qint64 maxOutputBytes,
	QByteArray& out,
	QString* errorOut,
	int maxCompressionRatio)
{
	out.clear();
	if (input.isEmpty())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Input data is empty.");
		}
		return false;
	}

	if (!isGzipMagic(input))
	{
		if (maxOutputBytes > 0 && static_cast<qint64>(input.size()) > maxOutputBytes)
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Input exceeds the maximum allowed size.");
			}
			return false;
		}
		out = input;
		return true;
	}

	const qint64 ratioCap = (maxCompressionRatio > 0 && input.size() > 0)
		? std::max<qint64>(4096LL, static_cast<qint64>(input.size()) * static_cast<qint64>(maxCompressionRatio))
		: maxOutputBytes;
	const qint64 hardCap = (maxOutputBytes > 0) ? std::min(maxOutputBytes, ratioCap) : ratioCap;

	z_stream zs{};
	zs.zalloc = Z_NULL;
	zs.zfree = Z_NULL;
	zs.opaque = Z_NULL;

	if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not initialize gzip decompression.");
		}
		return false;
	}

	zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.constData()));
	zs.avail_in = static_cast<uInt>(input.size());

	constexpr std::size_t kChunkSize = 65536U;
	char chunk[kChunkSize];
	int rc = Z_OK;

	do
	{
		zs.next_out = reinterpret_cast<Bytef*>(chunk);
		zs.avail_out = static_cast<uInt>(kChunkSize);
		rc = inflate(&zs, Z_NO_FLUSH);
		if (rc == Z_OK || rc == Z_STREAM_END)
		{
			const std::size_t produced = kChunkSize - static_cast<std::size_t>(zs.avail_out);
			if (produced > 0U)
			{
				const qint64 newSize = static_cast<qint64>(out.size()) + static_cast<qint64>(produced);
				if (hardCap > 0 && newSize > hardCap)
				{
					inflateEnd(&zs);
					out.clear();
					if (errorOut)
					{
						*errorOut = QStringLiteral("Decompressed gzip content exceeded the safety limit.");
					}
					return false;
				}
				out.append(chunk, static_cast<qsizetype>(produced));
			}
		}
		else
		{
			inflateEnd(&zs);
			out.clear();
			if (errorOut)
			{
				*errorOut = QStringLiteral("The gzip-compressed file is corrupt or truncated.");
			}
			return false;
		}
	}
	while (rc != Z_STREAM_END);

	inflateEnd(&zs);
	return true;
}

bool ArchiveUtil::gzipCompress(
	const QByteArray& input,
	QByteArray& out,
	QString* errorOut)
{
	out.clear();
	z_stream zs{};
	zs.zalloc = Z_NULL;
	zs.zfree = Z_NULL;
	zs.opaque = Z_NULL;

	if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not initialize gzip compression.");
		}
		return false;
	}

	const uLong bound = deflateBound(&zs, static_cast<uLong>(input.size()));
	out.resize(static_cast<qsizetype>(bound));

	zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.constData()));
	zs.avail_in = static_cast<uInt>(input.size());
	zs.next_out = reinterpret_cast<Bytef*>(out.data());
	zs.avail_out = static_cast<uInt>(out.size());

	const int rc = deflate(&zs, Z_FINISH);
	const uLong totalOut = zs.total_out;
	deflateEnd(&zs);

	if (rc != Z_STREAM_END)
	{
		out.clear();
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not compress data with gzip.");
		}
		return false;
	}

	out.resize(static_cast<qsizetype>(totalOut));
	return true;
}

bool ArchiveUtil::readAllBytes(const QString& path, QByteArray& out, QString* errorOut)
{
	out.clear();
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open file: %1").arg(path);
		}
		return false;
	}
	out = f.readAll();
	return true;
}

bool ArchiveUtil::writeBytesAtomically(const QString& path, const QByteArray& bytes, QString* errorOut)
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

} // namespace mxm
