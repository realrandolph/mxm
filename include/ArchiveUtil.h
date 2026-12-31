/*
 * ArchiveUtil.h - shared hardened ZIP and gzip utilities for MXM core services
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

#ifndef MXM_ARCHIVE_UTIL_H
#define MXM_ARCHIVE_UTIL_H

#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include "mxm_export.h"

namespace mxm
{

struct MXM_EXPORT ZipWriteEntry
{
	QString archivePath;
	QByteArray data;
};

struct MXM_EXPORT ZipEntryInfo
{
	QString archivePath;
	quint32 uncompressedSize = 0;
	quint32 compressedSize = 0;
	quint16 method = 0;
	bool isSymlink = false;
	bool isDirectory = false;
	quint32 crc = 0;
	quint32 localHeaderOffset = 0;
	quint32 externalAttr = 0;
};

struct MXM_EXPORT ArchiveLimits
{
	int maxEntries = 4096;
	qint64 maxSingleFileBytes = 256LL * 1024 * 1024;
	qint64 maxTotalUncompressedBytes = 1024LL * 1024 * 1024;
	int maxCompressionRatio = 200;
	bool rejectSymlinks = true;
};

//! Shared hardened ZIP and gzip helpers reused by ProjectPackageService
//! (.mxmp) and ProjectImportService / DAW import adapters.
class MXM_EXPORT ArchiveUtil
{
public:
	static constexpr std::uint16_t kMethodStored = 0U;
	static constexpr std::uint16_t kMethodDeflated = 8U;

	//! Strictly rejects empty paths, NUL bytes, backslashes, leading '/',
	//! Windows drive letters (e.g. "C:"), '.' / '..' traversal segments,
	//! and repeated empty path segments.
	static bool isSafeRelativeArchivePath(const QString& path);

	//! Verifies that @p candidatePath resolves strictly inside @p baseDirPath.
	static bool isPathWithinDirectory(const QString& candidatePath, const QString& baseDirPath);

	//! Writes a ZIP archive atomically via QSaveFile.
	static bool writeZipAtomically(
		const QString& targetPath,
		const std::vector<ZipWriteEntry>& entries,
		QString* errorOut = nullptr);

	//! Lists and validates entries in a ZIP file on disk without extracting them.
	static bool listZipEntries(
		const QString& zipPath,
		QVector<ZipEntryInfo>& entriesOut,
		const ArchiveLimits& limits = {},
		QString* errorOut = nullptr);

	//! Lists and validates entries from an in-memory ZIP buffer.
	static bool listZipEntriesFromBytes(
		const QByteArray& archiveBytes,
		QVector<ZipEntryInfo>& entriesOut,
		const ArchiveLimits& limits = {},
		QString* errorOut = nullptr);

	//! Reads and CRC-verifies a single entry from a ZIP file on disk.
	static bool readZipEntry(
		const QString& zipPath,
		const QString& archivePath,
		QByteArray& dataOut,
		const ArchiveLimits& limits = {},
		QString* errorOut = nullptr);

	//! Reads and CRC-verifies a single entry from a ZIP file on disk by seeking
	//! directly to its local header without loading the entire archive into memory.
	static bool readZipEntryFromFile(
		const QString& zipPath,
		const ZipEntryInfo& info,
		QByteArray& dataOut,
		const ArchiveLimits& limits = {},
		QString* errorOut = nullptr);

	//! Reads and CRC-verifies a single entry from an in-memory ZIP buffer.
	static bool readZipEntryFromBytes(
		const QByteArray& archiveBytes,
		const ZipEntryInfo& info,
		QByteArray& dataOut,
		const ArchiveLimits& limits = {},
		QString* errorOut = nullptr);

	//! Reads all non-directory entries from a ZIP file using bounded decompression.
	static bool readZipAllEntries(
		const QString& zipPath,
		std::map<QString, QByteArray>& entriesOut,
		const ArchiveLimits& limits = {},
		QString* errorOut = nullptr);

	//! Decompresses gzip-wrapped bytes (magic 0x1f 0x8b) with strict output byte
	//! and compression-ratio caps. If @p input does not start with the gzip magic
	//! header, passes it through cleanly (checking @p maxOutputBytes).
	static bool gzipDecompressBounded(
		const QByteArray& input,
		qint64 maxOutputBytes,
		QByteArray& out,
		QString* errorOut = nullptr,
		int maxCompressionRatio = 200);

	//! Compresses raw bytes into a standard gzip stream (useful for tests/fixtures).
	static bool gzipCompress(
		const QByteArray& input,
		QByteArray& out,
		QString* errorOut = nullptr);

	//! Reads all bytes from @p path into @p out.
	static bool readAllBytes(const QString& path, QByteArray& out, QString* errorOut = nullptr);

	//! Writes @p bytes to @p path atomically via QSaveFile, creating parent dirs.
	static bool writeBytesAtomically(const QString& path, const QByteArray& bytes, QString* errorOut = nullptr);

	//! Standard CRC-32 calculation via zlib.
	static quint32 computeCrc32(const QByteArray& data);
};

} // namespace mxm

#endif // MXM_ARCHIVE_UTIL_H
