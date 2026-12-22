/*
 * mxm_schema_gen.cpp - build-time generator for the authoritative MXM project schema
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
 *
 */

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTextStream>
#include <cstdio>

#include "ProjectSchema.h"

namespace mxm
{

int runSchemaGen(const QStringList& args)
{
	QString outputPath;
	QString verifyPath;

	for (int i = 1; i < args.size(); ++i)
	{
		const QString& arg = args.at(i);
		if (arg == QStringLiteral("--output") && i + 1 < args.size())
		{
			outputPath = args.at(++i);
		}
		else if (arg == QStringLiteral("--verify") && i + 1 < args.size())
		{
			verifyPath = args.at(++i);
		}
		else if (arg == QStringLiteral("--help") || arg == QStringLiteral("-h"))
		{
			QTextStream out(stdout);
			out << "Usage: mxm-schema-gen [--output <path> | --verify <path>]\n";
			return 0;
		}
		else
		{
			QTextStream err(stderr);
			err << "Unknown or incomplete argument: " << arg << '\n';
			return 2;
		}
	}

	const QByteArray json = ProjectSchema::toJson();

	if (!verifyPath.isEmpty())
	{
		QFile file(verifyPath);
		if (!file.open(QIODevice::ReadOnly))
		{
			QTextStream err(stderr);
			err << "Failed to open schema file for verification: " << verifyPath << '\n';
			return 1;
		}
		const QByteArray existing = file.readAll();
		if (existing != json)
		{
			QTextStream err(stderr);
			err << "Schema file is out of date: " << verifyPath << '\n';
			return 1;
		}
		return 0;
	}

	if (!outputPath.isEmpty())
	{
		const QFileInfo info(outputPath);
		if (!QDir().mkpath(info.absolutePath()))
		{
			QTextStream err(stderr);
			err << "Failed to create output directory: " << info.absolutePath() << '\n';
			return 1;
		}

		QSaveFile out(outputPath);
		if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
		{
			QTextStream err(stderr);
			err << "Failed to open output file: " << outputPath << '\n';
			return 1;
		}
		if (out.write(json) != json.size() || !out.commit())
		{
			QTextStream err(stderr);
			err << "Failed to write schema file: " << outputPath << '\n';
			return 1;
		}
		return 0;
	}

	if (std::fwrite(json.constData(), 1, static_cast<std::size_t>(json.size()), stdout)
		!= static_cast<std::size_t>(json.size()))
	{
		return 1;
	}
	return 0;
}

} // namespace mxm

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);
	return mxm::runSchemaGen(app.arguments());
}
