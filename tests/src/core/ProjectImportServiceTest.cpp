/*
 * ProjectImportServiceTest.cpp - regression tests for import staging lifecycle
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

#include <memory>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include "ProjectImportReportDialog.h"
#include "ProjectImportService.h"
#include "ProjectStoragePaths.h"

using namespace mxm;
using namespace mxm::gui;

namespace
{

enum class StubMode
{
	Succeed,
	FailConvert,
	CancelInsideConvert
};

struct StubState
{
	StubMode mode = StubMode::Succeed;
	QString lastSelectedCandidateId;
	QString lastRelinkedAsset;
	int convertCount = 0;
	QString stagedRelativePath = QStringLiteral("resources/asset.wav");
	QByteArray stagedBytes = QByteArrayLiteral("staged-audio-bytes");
};

class StubImportAdapter : public IProjectImportAdapter
{
public:
	explicit StubImportAdapter(StubState* state)
		: m_state(state)
	{
	}

	ImportAdapterInfo info() const override
	{
		return {
			QStringLiteral("stub-import"),
			QStringLiteral("Stub Import"),
			{ QStringLiteral("stub") },
			QStringLiteral("Stub Import (*.stub)")
		};
	}

	bool canHandle(const QString& sourcePath) const override
	{
		return sourcePath.endsWith(QStringLiteral(".stub"), Qt::CaseInsensitive);
	}

	bool inspectCandidates(const QString& sourcePath, QVector<ImportCandidate>& out, QString*) const override
	{
		out.push_back({ QStringLiteral("candidate-b"), QFileInfo(sourcePath).completeBaseName(), {}, 1 });
		return true;
	}

	bool convert(
		const QString& sourcePath,
		const ImportOptions& options,
		const QString& stagingDir,
		const ProjectLoadCallbacks&,
		ImportReport& reportOut) const override
	{
		++m_state->convertCount;
		m_state->lastSelectedCandidateId = options.selectedCandidateId;
		m_state->lastRelinkedAsset = options.relinkedAssets.value(QStringLiteral("asset-1"));

		reportOut.adapterId = info().id;
		reportOut.sourcePath = sourcePath;
		reportOut.stagingDir = stagingDir;
		reportOut.assetBaseDir = stagingDir;

		if (m_state->mode == StubMode::CancelInsideConvert)
		{
			reportOut.ok = false;
			reportOut.cancelled = true;
			return false;
		}
		if (m_state->mode == StubMode::FailConvert)
		{
			reportOut.ok = false;
			reportOut.fatalError = true;
			reportOut.fatalErrorMessage = QStringLiteral("forced conversion failure");
			return false;
		}

		const QString stagedFile = QDir(stagingDir).filePath(m_state->stagedRelativePath);
		if (!QDir().mkpath(QFileInfo(stagedFile).absolutePath()))
		{
			return false;
		}
		QFile file(stagedFile);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
			|| file.write(m_state->stagedBytes)
				!= static_cast<qint64>(m_state->stagedBytes.size()))
		{
			return false;
		}
		file.close();

		reportOut.ok = true;
		reportOut.nativeProjectXml = QByteArrayLiteral("<lmms-project/>");
		return true;
	}

private:
	StubState* m_state = nullptr;
};

QByteArray readBytes(const QString& path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
	{
		return {};
	}
	return file.readAll();
}

QStringList stagingDirNames()
{
	return QDir(ProjectImportService::stagingRootDir())
		.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
}

void dismissNextMessageBox()
{
	QTimer::singleShot(0, [] {
		QWidget* modal = QApplication::activeModalWidget();
		if (auto* box = qobject_cast<QMessageBox*>(modal))
		{
			box->accept();
			return;
		}
		for (QWidget* widget : QApplication::topLevelWidgets())
		{
			if (auto* box = qobject_cast<QMessageBox*>(widget))
			{
				box->accept();
				return;
			}
		}
	});
}

} // namespace

class ProjectImportServiceTest : public QObject
{
	Q_OBJECT

private slots:
	void failedRelinkPreservesPriorStagingAndSelectedCandidate()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		StubState state;
		ProjectImportService service;
		service.registerAdapter(std::make_unique<StubImportAdapter>(&state));

		const QString sourcePath = tmp.filePath(QStringLiteral("project.stub"));
		{
			QFile file(sourcePath);
			QVERIFY(file.open(QIODevice::WriteOnly));
			QCOMPARE(file.write("stub"), static_cast<qint64>(4));
		}

		ImportOptions options;
		options.selectedCandidateId = QStringLiteral("candidate-b");
		ImportReport prior = service.prepareImport(QStringLiteral("stub-import"), sourcePath, options);
		QVERIFY2(prior.ok, qPrintable(prior.fatalErrorMessage));
		QCOMPARE(state.lastSelectedCandidateId, QStringLiteral("candidate-b"));
		QVERIFY(QDir(prior.stagingDir).exists());
		const QString priorStagedFile = QDir(prior.stagingDir).filePath(state.stagedRelativePath);
		QCOMPARE(readBytes(priorStagedFile), state.stagedBytes);

		QHash<QString, QString> relinks;
		relinks.insert(QStringLiteral("asset-1"), tmp.filePath(QStringLiteral("replacement.wav")));

		state.mode = StubMode::FailConvert;
		ImportReport failed = service.relinkAndRebuild(prior, relinks);
		QVERIFY(!failed.ok);
		QVERIFY(failed.fatalError);
		QVERIFY(failed.stagingDir.isEmpty());
		QCOMPARE(state.lastSelectedCandidateId, QStringLiteral("candidate-b"));
		QCOMPARE(state.lastRelinkedAsset, tmp.filePath(QStringLiteral("replacement.wav")));
		QVERIFY(QDir(prior.stagingDir).exists());
		QCOMPARE(readBytes(priorStagedFile), state.stagedBytes);
		QCOMPARE(stagingDirNames(), QStringList{ QFileInfo(prior.stagingDir).fileName() });

		// The prior report remains usable after a failed rebuild and still keeps
		// the selected candidate. Only a successful rebuild retires prior staging.
		state.mode = StubMode::Succeed;
		ImportReport rebuilt = service.relinkAndRebuild(prior, relinks);
		QVERIFY2(rebuilt.ok, qPrintable(rebuilt.fatalErrorMessage));
		QCOMPARE(state.lastSelectedCandidateId, QStringLiteral("candidate-b"));
		QVERIFY(!rebuilt.stagingDir.isEmpty());
		QVERIFY(rebuilt.stagingDir != prior.stagingDir);
		QVERIFY(!QDir(prior.stagingDir).exists());
		QVERIFY(QDir(rebuilt.stagingDir).exists());
		QCOMPARE(stagingDirNames(), QStringList{ QFileInfo(rebuilt.stagingDir).fileName() });

		ProjectImportService::cleanupStaging(rebuilt.stagingDir);
	}

	void cancelledRelinkPreservesPriorStagingAndSelectedCandidate()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		StubState state;
		ProjectImportService service;
		service.registerAdapter(std::make_unique<StubImportAdapter>(&state));

		const QString sourcePath = tmp.filePath(QStringLiteral("project.stub"));
		{
			QFile file(sourcePath);
			QVERIFY(file.open(QIODevice::WriteOnly));
			QCOMPARE(file.write("stub"), static_cast<qint64>(4));
		}

		ImportOptions options;
		options.selectedCandidateId = QStringLiteral("candidate-b");
		ImportReport prior = service.prepareImport(QStringLiteral("stub-import"), sourcePath, options);
		QVERIFY2(prior.ok, qPrintable(prior.fatalErrorMessage));
		const QString priorStagedFile = QDir(prior.stagingDir).filePath(state.stagedRelativePath);
		QCOMPARE(readBytes(priorStagedFile), state.stagedBytes);

		QHash<QString, QString> relinks;
		relinks.insert(QStringLiteral("asset-1"), tmp.filePath(QStringLiteral("replacement.wav")));

		ProjectLoadCallbacks callbacks;
		callbacks.isCancelled = [] { return true; };
		ImportReport cancelledBeforeConvert = service.relinkAndRebuild(prior, relinks, callbacks);
		QVERIFY(!cancelledBeforeConvert.ok);
		QVERIFY(cancelledBeforeConvert.cancelled);
		QVERIFY(cancelledBeforeConvert.stagingDir.isEmpty());
		QVERIFY(QDir(prior.stagingDir).exists());
		QCOMPARE(readBytes(priorStagedFile), state.stagedBytes);
		QCOMPARE(stagingDirNames(), QStringList{ QFileInfo(prior.stagingDir).fileName() });

		state.mode = StubMode::CancelInsideConvert;
		ImportReport cancelledDuringConvert = service.relinkAndRebuild(prior, relinks);
		QVERIFY(!cancelledDuringConvert.ok);
		QVERIFY(cancelledDuringConvert.cancelled);
		QVERIFY(cancelledDuringConvert.stagingDir.isEmpty());
		QCOMPARE(state.lastSelectedCandidateId, QStringLiteral("candidate-b"));
		QCOMPARE(state.lastRelinkedAsset, tmp.filePath(QStringLiteral("replacement.wav")));
		QVERIFY(QDir(prior.stagingDir).exists());
		QCOMPARE(readBytes(priorStagedFile), state.stagedBytes);
		QCOMPARE(stagingDirNames(), QStringList{ QFileInfo(prior.stagingDir).fileName() });

		state.mode = StubMode::Succeed;
		ImportReport rebuilt = service.relinkAndRebuild(prior, relinks);
		QVERIFY2(rebuilt.ok, qPrintable(rebuilt.fatalErrorMessage));
		QCOMPARE(state.lastSelectedCandidateId, QStringLiteral("candidate-b"));
		QVERIFY(!QDir(prior.stagingDir).exists());
		QVERIFY(QDir(rebuilt.stagingDir).exists());
		QCOMPARE(stagingDirNames(), QStringList{ QFileInfo(rebuilt.stagingDir).fileName() });

		ProjectImportService::cleanupStaging(rebuilt.stagingDir);
	}

	void promoteFailsWhenStagingDirectoryIsMissing()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		StubState state;
		ProjectImportService service;
		service.registerAdapter(std::make_unique<StubImportAdapter>(&state));

		const QString sourcePath = tmp.filePath(QStringLiteral("project.stub"));
		{
			QFile file(sourcePath);
			QVERIFY(file.open(QIODevice::WriteOnly));
			QCOMPARE(file.write("stub"), static_cast<qint64>(4));
		}

		ImportReport prior = service.prepareImport(QStringLiteral("stub-import"), sourcePath);
		QVERIFY2(prior.ok, qPrintable(prior.fatalErrorMessage));
		ProjectImportService::cleanupStaging(prior.stagingDir);
		QVERIFY(!QDir(prior.stagingDir).exists());

		QString managedDir = QStringLiteral("stale");
		QString error;
		QVERIFY(!ProjectImportService::promoteStagedAssetsToManagedDir(
			prior.stagingDir, QStringLiteral("Missing"), &managedDir, &error));
		QVERIFY(managedDir.isEmpty());
		QVERIFY(!error.isEmpty());
		QVERIFY(!QDir(ProjectImportService::stagingRootDir()).exists()
			|| QDir(ProjectImportService::stagingRootDir())
				   .entryList(QDir::Dirs | QDir::NoDotAndDotDot)
				   .isEmpty());
	}

	void dialogRelinkFailureRevertsPendingRelinkAndKeepsReport()
	{
		ImportReport initial;
		initial.ok = true;
		initial.adapterId = QStringLiteral("stub-import");
		initial.sourcePath = QStringLiteral("/tmp/source.stub");
		initial.sourceDisplayName = QStringLiteral("source");
		initial.stagingDir = QStringLiteral("/tmp/staging-old");
		initial.assetBaseDir = QStringLiteral("/tmp/staging-old");
		ImportAssetRequirement missingAsset;
		missingAsset.key = QStringLiteral("asset-1");
		missingAsset.originalReference = QStringLiteral("Samples/kick.wav");
		missingAsset.displayName = QStringLiteral("kick.wav");
		missingAsset.missing = true;
		initial.assets.push_back(missingAsset);
		initial.diagnostics.push_back({
			ImportDiagnosticSeverity::Warning,
			ImportDiagnosticCategory::MissingAsset,
			QStringLiteral("Track 1"),
			QStringLiteral("kick.wav"),
			QStringLiteral("Referenced audio file was not found."),
			QStringLiteral("asset-1")
		});

		ProjectImportReportDialog dialog(initial);
		bool failNext = true;
		int callbackCalls = 0;
		QString lastRelinkPath;
		dialog.setRelinkCallback([&](const ImportReport& prior, const QHash<QString, QString>& relinked) {
			++callbackCalls;
			lastRelinkPath = relinked.value(QStringLiteral("asset-1"));
			ImportReport updated = prior;
			if (failNext)
			{
				updated.ok = false;
				updated.fatalError = true;
				updated.fatalErrorMessage = QStringLiteral("forced relink failure");
				updated.stagingDir.clear();
				updated.assetBaseDir.clear();
				return updated;
			}
			updated.stagingDir = QStringLiteral("/tmp/staging-new");
			updated.assetBaseDir = QStringLiteral("/tmp/staging-new");
			for (auto& asset : updated.assets)
			{
				if (asset.key == QStringLiteral("asset-1"))
				{
					asset.missing = false;
					asset.ambiguous = false;
					asset.resolvedSourcePath = relinked.value(QStringLiteral("asset-1"));
				}
			}
			QVector<ImportDiagnostic> remaining;
			for (const auto& diagnostic : updated.diagnostics)
			{
				if (diagnostic.category == ImportDiagnosticCategory::MissingAsset
					&& diagnostic.assetKey == QStringLiteral("asset-1"))
				{
					continue;
				}
				remaining.push_back(diagnostic);
			}
			updated.diagnostics = std::move(remaining);
			return updated;
		});

		dismissNextMessageBox();
		QVERIFY(!dialog.applyRelink(QStringLiteral("asset-1"), QStringLiteral("/tmp/bad.wav")));
		QCOMPARE(callbackCalls, 1);
		QCOMPARE(lastRelinkPath, QStringLiteral("/tmp/bad.wav"));
		QVERIFY(dialog.relinkedAssets().isEmpty());
		QCOMPARE(dialog.currentReport().stagingDir, QStringLiteral("/tmp/staging-old"));
		QCOMPARE(dialog.currentReport().missingAssetCount(), 1);

		failNext = false;
		QVERIFY(dialog.applyRelink(QStringLiteral("asset-1"), QStringLiteral("/tmp/good.wav")));
		QCOMPARE(callbackCalls, 2);
		QCOMPARE(dialog.relinkedAssets().value(QStringLiteral("asset-1")), QStringLiteral("/tmp/good.wav"));
		QCOMPARE(dialog.currentReport().stagingDir, QStringLiteral("/tmp/staging-new"));
		QCOMPARE(dialog.currentReport().missingAssetCount(), 0);

		failNext = true;
		dismissNextMessageBox();
		QVERIFY(!dialog.applyRelink(QStringLiteral("asset-1"), QStringLiteral("/tmp/bad2.wav")));
		QCOMPARE(callbackCalls, 3);
		QCOMPARE(lastRelinkPath, QStringLiteral("/tmp/bad2.wav"));
		QCOMPARE(dialog.relinkedAssets().value(QStringLiteral("asset-1")), QStringLiteral("/tmp/good.wav"));
		QCOMPARE(dialog.currentReport().stagingDir, QStringLiteral("/tmp/staging-new"));
		QCOMPARE(dialog.currentReport().missingAssetCount(), 0);
	}
};

QTEST_MAIN(ProjectImportServiceTest)
#include "ProjectImportServiceTest.moc"
