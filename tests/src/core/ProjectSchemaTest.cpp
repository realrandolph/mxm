/*
 * ProjectSchemaTest.cpp - tests for authoritative .mmp schema generation and validation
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

#include <QDomDocument>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include "DataFile.h"
#include "Engine.h"
#include "ProjectSchema.h"
#include "Song.h"

namespace mxm
{

class ProjectSchemaTest : public QObject
{
	Q_OBJECT

private slots:
	void deterministicJsonGeneration()
	{
		const QByteArray first = ProjectSchema::toJson();
		const QByteArray second = ProjectSchema::toJson();

		QVERIFY(!first.isEmpty());
		QCOMPARE(first, second);
		QVERIFY(first.endsWith('\n'));

		QJsonParseError err{};
		const QJsonDocument doc = QJsonDocument::fromJson(first, &err);
		QVERIFY2(err.error == QJsonParseError::NoError, qPrintable(err.errorString()));
		QVERIFY(doc.isObject());

		const QJsonObject root = doc.object();
		QCOMPARE(root.value(QStringLiteral("formatVersion")).toInt(),
			static_cast<int>(ProjectSchema::formatVersion()));
		QCOMPARE(root.value(QStringLiteral("schemaVersion")).toString(),
			ProjectSchema::schemaVersion());
		QCOMPARE(root.value(QStringLiteral("rootElement")).toString(),
			QStringLiteral("lmms-project"));
		QVERIFY(root.value(QStringLiteral("elements")).toArray().size() > 20);
		QVERIFY(root.value(QStringLiteral("assetReferences")).toArray().size() >= 13);
	}

	void generatedArtifactMatchesRuntime()
	{
#ifdef MXM_GENERATED_SCHEMA_PATH
		QFile file(QString::fromUtf8(MXM_GENERATED_SCHEMA_PATH));
		QVERIFY2(file.exists(), qPrintable(QStringLiteral("Missing generated schema: %1").arg(file.fileName())));
		QVERIFY(file.open(QIODevice::ReadOnly));
		const QByteArray diskBytes = file.readAll();
		QCOMPARE(diskBytes, ProjectSchema::toJson());
#else
		QSKIP("MXM_GENERATED_SCHEMA_PATH not defined");
#endif
	}

	void noDriftWithDataFile()
	{
		QCOMPARE(ProjectSchema::formatVersion(), DataFile::currentFileVersion());

		// Every DataFile::elementsWithResources() entry must be listed as bundleable in ProjectSchema.
		const auto& refs = ProjectSchema::assetReferences();
		for (const auto& [elementName, attrNames] : DataFile::elementsWithResources())
		{
			for (const auto& attrName : attrNames)
			{
				bool found = false;
				for (const auto& ref : refs)
				{
					if (ref.elementName == elementName && ref.attributeName == attrName)
					{
						QVERIFY2(ref.bundleable,
							qPrintable(QStringLiteral("Expected %1/@%2 to be bundleable").arg(elementName, attrName)));
						found = true;
						break;
					}
				}
				QVERIFY2(found,
					qPrintable(QStringLiteral("Missing asset ref %1/@%2 in ProjectSchema").arg(elementName, attrName)));
			}
		}

		// All DataFile::allTypes() must appear in the JSON supportedTypes array.
		const QJsonDocument doc = QJsonDocument::fromJson(ProjectSchema::toJson());
		const QJsonArray supportedJson = doc.object().value(QStringLiteral("supportedTypes")).toArray();
		QSet<QString> supportedSet;
		for (const auto& val : supportedJson)
		{
			supportedSet.insert(val.toString());
		}

		for (const auto type : DataFile::allTypes())
		{
			const QString name = DataFile::typeToString(type);
			QVERIFY2(supportedSet.contains(name),
				qPrintable(QStringLiteral("Missing DataFile type '%1' in schema supportedTypes").arg(name)));
		}
	}

	void validateRealSavedProjectRoundTrip()
	{
		Engine::init(true);
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		Song* song = Engine::getSong();
		QVERIFY(song != nullptr);
		song->clearProject();

		const QString mmpPath = tempDir.filePath(QStringLiteral("roundtrip.mmp"));
		const QString mmpzPath = tempDir.filePath(QStringLiteral("roundtrip.mmpz"));

		QVERIFY(song->saveProjectFile(mmpPath, false));
		QVERIFY(song->saveProjectFile(mmpzPath, false));

		DataFile mmpDoc(mmpPath);
		const SchemaValidationResult mmpResult = ProjectSchema::validate(mmpDoc);
		QVERIFY2(mmpResult.valid(),
			qPrintable(mmpResult.issues.empty() ? QString() : mmpResult.issues.front().message));

		DataFile mmpzDoc(mmpzPath);
		const SchemaValidationResult mmpzResult = ProjectSchema::validate(mmpzDoc);
		QVERIFY2(mmpzResult.valid(),
			qPrintable(mmpzResult.issues.empty() ? QString() : mmpzResult.issues.front().message));

		Engine::destroy();
	}

	void validateOpaquePluginSubtrees()
	{
		const QByteArray xml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"PluginTrack\" muted=\"0\" solo=\"0\">\n"
			"        <instrumenttrack vol=\"100\" pan=\"0\" pan_z=\"25\" lfe=\"10\" channel_layout=\"7.1.2\">\n"
			"          <instrument name=\"vst3instrument\">\n"
			"            <vst3instrument unknown_attr=\"abc\">\n"
			"              <state encoding=\"base64\" custom=\"1\">AQIDBA==</state>\n"
			"              <arbitraryNestedElement foo=\"bar\"/>\n"
			"            </vst3instrument>\n"
			"          </instrument>\n"
			"          <fxchain enabled=\"1\" numofeffects=\"1\">\n"
			"            <effect name=\"lv2effect\" on=\"1\" wet=\"1\">\n"
			"              <lv2controls>\n"
			"                <lv2state uri=\"http://example.org/plugin\" weirdAttr=\"xyz\"/>\n"
			"              </lv2controls>\n"
			"            </effect>\n"
			"          </fxchain>\n"
			"        </instrumenttrack>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer>\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\" soloed=\"0\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";
		QDomDocument doc;
		QVERIFY(doc.setContent(xml));

		const SchemaValidationResult res = ProjectSchema::validate(doc);
		QVERIFY2(res.valid(),
			qPrintable(res.issues.empty() ? QString() : res.issues.front().message));
	}

	void validateRejectsMalformedProjects()
	{
		// Empty document -> missing_root
		{
			QDomDocument doc;
			const auto res = ProjectSchema::validate(doc);
			QVERIFY(!res.valid());
			QCOMPARE(res.issues.front().code, QStringLiteral("missing_root"));
		}

		// Wrong root tag -> invalid_root
		{
			QDomDocument doc;
			QVERIFY(doc.setContent(QByteArray("<not-a-project/>")));
			const auto res = ProjectSchema::validate(doc);
			QVERIFY(!res.valid());
			QCOMPARE(res.issues.front().code, QStringLiteral("invalid_root"));
		}

		// Missing <head> -> missing_required_child
		{
			QDomDocument doc;
			QVERIFY(doc.setContent(QByteArray("<lmms-project version=\"31\" type=\"song\"><song/></lmms-project>")));
			const auto res = ProjectSchema::validate(doc);
			QVERIFY(!res.valid());
			bool found = false;
			for (const auto& issue : res.issues)
			{
				if (issue.code == QStringLiteral("missing_required_child")) { found = true; }
			}
			QVERIFY(found);
		}

		// Invalid bpm float -> invalid_float
		{
			QDomDocument doc;
			QVERIFY(doc.setContent(QByteArray(
				"<lmms-project version=\"31\" type=\"song\">"
				"<head bpm=\"notanumber\"/>"
				"<song/>"
				"</lmms-project>")));
			const auto res = ProjectSchema::validate(doc);
			QVERIFY(!res.valid());
			bool found = false;
			for (const auto& issue : res.issues)
			{
				if (issue.code == QStringLiteral("invalid_float")) { found = true; }
			}
			QVERIFY(found);
		}

		// Invalid track type enum -> invalid_enum
		{
			QDomDocument doc;
			QVERIFY(doc.setContent(QByteArray(
				"<lmms-project version=\"31\" type=\"song\">"
				"<head bpm=\"120\"/>"
				"<song><trackcontainer type=\"song\"><track type=\"999\" name=\"Bad\"/></trackcontainer></song>"
				"</lmms-project>")));
			const auto res = ProjectSchema::validate(doc);
			QVERIFY(!res.valid());
			bool found = false;
			for (const auto& issue : res.issues)
			{
				if (issue.code == QStringLiteral("invalid_enum")) { found = true; }
			}
			QVERIFY(found);
		}
	}

	void canonicalizeXmlIsDeterministic()
	{
		QDomDocument docA;
		QVERIFY(docA.setContent(QByteArray(
			"<lmms-project type=\"song\" version=\"31\">"
			"<head timesig_denominator=\"4\" bpm=\"128\" timesig_numerator=\"4\"/>"
			"<song><trackcontainer type=\"song\"><track name=\"Lead\" type=\"0\">"
			"<metadataNode metadata=\"1\" foo=\"bar\"/>"
			"</track></trackcontainer></song>"
			"</lmms-project>")));

		QDomDocument docB;
		QVERIFY(docB.setContent(QByteArray(
			"<lmms-project version=\"31\" type=\"song\">"
			"<head bpm=\"128\" timesig_numerator=\"4\" timesig_denominator=\"4\"/>"
			"<song><trackcontainer type=\"song\"><track type=\"0\" name=\"Lead\"/>"
			"</trackcontainer></song>"
			"</lmms-project>")));

		const QString canonA = ProjectSchema::canonicalizeXml(docA);
		const QString canonB = ProjectSchema::canonicalizeXml(docB);
		QCOMPARE(canonA, canonB);
		QVERIFY(!canonA.contains(QStringLiteral("metadataNode")));
	}
};

} // namespace mxm

QTEST_GUILESS_MAIN(mxm::ProjectSchemaTest)
#include "ProjectSchemaTest.moc"
