/*
 * ExportProjectDialog.cpp - implementation of dialog for exporting project
 *
 * Copyright (c) 2004-2013 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "ExportProjectDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include "Engine.h"
#include "Mixer.h"
#include "ProjectRenderer.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui {

namespace {
constexpr auto maxCompressionLevel = 8;
constexpr auto defaultCompressionLevel = 5;
constexpr auto defaultBitRate = SUPPORTED_BITRATES[2];
constexpr auto defaultBitDepth = OutputSettings::BitDepth::Depth24Bit;
constexpr auto defaultStereoMode = OutputSettings::StereoMode::Stereo;
constexpr auto maxLoopRepeat = std::numeric_limits<int>::max();
} // namespace

ExportProjectDialog::ExportProjectDialog(const QString& path, Mode mode, QWidget* parent)
	: QDialog(parent)
	, m_fileFormatLabel(new QLabel(tr("File format:")))
	, m_fileFormatComboBox(new QComboBox())
	, m_sampleRateLabel(new QLabel(tr("Sampling rate:")))
	, m_sampleRateComboBox(new QComboBox())
	, m_bitRateLabel(new QLabel(tr("Bit rate:")))
	, m_bitRateComboBox(new QComboBox())
	, m_bitDepthLabel(new QLabel(tr("Bit depth:")))
	, m_bitDepthComboBox(new QComboBox())
	, m_stereoModeLabel(new QLabel(tr("Stereo mode:")))
	, m_stereoModeComboBox(new QComboBox())
	, m_compressionLevelLabel(new QLabel(tr("Compression level:")))
	, m_compressionLevelComboBox(new QComboBox())
	, m_fileFormatSettingsGroupBox(new QGroupBox(tr("File format settings")))
	, m_fileFormatSettingsLayout(new QFormLayout(m_fileFormatSettingsGroupBox))
	, m_exportAsLoopBox(new QCheckBox(tr("Export as loop (remove extra bar)")))
	, m_exportBetweenLoopMarkersBox(new QCheckBox(tr("Export between loop markers")))
	, m_hrtfBinauralBox(new QCheckBox(tr("Mastered stereo (HRTF binaural)")))
	, m_loopRepeatLabel(new QLabel(tr("Render looped section:")))
	, m_loopRepeatBox(new QSpinBox())
	, m_startButton(new QPushButton(mode == Mode::ExportTracks ? tr("Export Stems") : tr("Export Audio")))
	, m_cancelButton(new QPushButton(tr("Cancel")))
	, m_progressBar(new QProgressBar())
	, m_path(path)
	, m_mode(mode)
{
	setWindowTitle(m_mode == Mode::ExportTracks ? tr("Export Tracks / Stems") : tr("Export Audio"));
	setAccessibleName(windowTitle());
	setMinimumWidth(460);

	m_fileFormatComboBox->setAccessibleName(tr("File format"));
	m_sampleRateComboBox->setAccessibleName(tr("Sampling rate"));
	m_bitRateComboBox->setAccessibleName(tr("Bit rate"));
	m_bitDepthComboBox->setAccessibleName(tr("Bit depth"));
	m_stereoModeComboBox->setAccessibleName(tr("Stereo mode"));
	m_compressionLevelComboBox->setAccessibleName(tr("Compression level"));
	m_exportAsLoopBox->setAccessibleName(tr("Export as loop"));
	m_exportBetweenLoopMarkersBox->setAccessibleName(tr("Export between loop markers"));
	m_hrtfBinauralBox->setAccessibleName(tr("Mastered stereo HRTF binaural"));
	m_loopRepeatBox->setAccessibleName(tr("Loop repeat count"));
	m_startButton->setAccessibleName(m_startButton->text());
	m_startButton->setProperty("role", QStringLiteral("primary"));
	m_startButton->setDefault(true);
	m_cancelButton->setAccessibleName(tr("Cancel export"));
	m_progressBar->setAccessibleName(tr("Export progress"));
	m_progressBar->setProperty("role", QStringLiteral("modal"));

	for (const auto& device : ProjectRenderer::fileEncodeDevices)
	{
		if (!device.isAvailable()) { continue; }
		m_fileFormatComboBox->addItem(tr(device.m_description), static_cast<int>(device.m_fileFormat));
	}

	for (const auto& sampleRate : SUPPORTED_SAMPLERATES)
	{
		const auto khz = QString::number(static_cast<double>(sampleRate) / 1000.0, 'g', 4);
		m_sampleRateComboBox->addItem(tr("%1 kHz").arg(khz), sampleRate);
	}

	for (const auto& bitRate : SUPPORTED_BITRATES)
	{
		m_bitRateComboBox->addItem(tr("%1 kbps").arg(QString::number(bitRate)), bitRate);
	}

	for (auto i = 0; i < static_cast<int>(OutputSettings::BitDepth::Count); ++i)
	{
		switch (static_cast<OutputSettings::BitDepth>(i))
		{
		case OutputSettings::BitDepth::Depth16Bit:
			m_bitDepthComboBox->addItem(tr("16-bit"), i);
			break;
		case OutputSettings::BitDepth::Depth24Bit:
			m_bitDepthComboBox->addItem(tr("24-bit"), i);
			break;
		case OutputSettings::BitDepth::Depth32Bit:
			m_bitDepthComboBox->addItem(tr("32-bit float"), i);
			break;
		default:
			assert(false && "invalid or unsupported bit depth");
			break;
		}
	}

	for (auto i = 0; i < static_cast<int>(OutputSettings::StereoMode::Count); ++i)
	{
		switch (static_cast<OutputSettings::StereoMode>(i))
		{
		case OutputSettings::StereoMode::Mono:
			m_stereoModeComboBox->addItem(tr("Mono"), i);
			break;
		case OutputSettings::StereoMode::Stereo:
			m_stereoModeComboBox->addItem(tr("Stereo"), i);
			break;
		case OutputSettings::StereoMode::JointStereo:
			m_stereoModeComboBox->addItem(tr("Joint stereo"), i);
			break;
		default:
			assert(false && "invalid or unsupported stereo mode");
			break;
		}
	}

	for (auto i = 0; i <= maxCompressionLevel; ++i)
	{
		const auto compressionValue = static_cast<float>(i) / maxCompressionLevel;
		switch (i)
		{
		case 0:
			m_compressionLevelComboBox->addItem(tr("%1 (Fastest, biggest)").arg(i), compressionValue);
			break;
		case maxCompressionLevel:
			m_compressionLevelComboBox->addItem(tr("%1 (Slowest, smallest)").arg(i), compressionValue);
			break;
		default:
			m_compressionLevelComboBox->addItem(QString::number(i), compressionValue);
			break;
		}
	}


	auto* destLabel = new QLabel(tr("Destination:"), this);
	destLabel->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	destLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	auto* destPathEdit = new QLineEdit(QDir::toNativeSeparators(m_path), this);
	destPathEdit->setObjectName(QStringLiteral("exportDestinationPath"));
	destPathEdit->setReadOnly(true);
	destPathEdit->setAccessibleName(tr("Output destination path"));
	destPathEdit->setToolTip(QDir::toNativeSeparators(m_path));
	destPathEdit->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
	destPathEdit->setStyleSheet(QStringLiteral("color: %1; background-color: %2; border: 1px solid %3; border-radius: 3px; padding: 4px 7px;")
		.arg(theme::cssColor(theme::textPrimary()),
			theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::hairline())));

	auto* destLayout = new QVBoxLayout();
	destLayout->setSpacing(theme::SpaceXS);
	destLayout->addWidget(destLabel);
	destLayout->addWidget(destPathEdit);

	auto loopRepeatLayout = new QHBoxLayout{};
	loopRepeatLayout->setSpacing(theme::SpaceSM);
	loopRepeatLayout->addWidget(m_loopRepeatLabel);
	loopRepeatLayout->addWidget(m_loopRepeatBox);
	loopRepeatLayout->addStretch(1);

	auto updateLoopRepeatEnabled = [this] {
		const bool enabled = m_exportAsLoopBox->isChecked() || m_exportBetweenLoopMarkersBox->isChecked();
		m_loopRepeatLabel->setEnabled(enabled);
		m_loopRepeatBox->setEnabled(enabled);
	};
	connect(m_exportAsLoopBox, &QCheckBox::toggled, this, updateLoopRepeatEnabled);
	connect(m_exportBetweenLoopMarkersBox, &QCheckBox::toggled, this, updateLoopRepeatEnabled);
	updateLoopRepeatEnabled();

	const auto masterLayout = Engine::mixer() ? Engine::mixer()->masterLayout() : AudioChannelLayout::stereo();
	const bool masterIsSurround = masterLayout.channels() > DEFAULT_CHANNELS;
	m_hrtfBinauralBox->setEnabled(masterIsSurround);
	m_hrtfBinauralBox->setChecked(false);
	m_hrtfBinauralBox->setToolTip(masterIsSurround
		? tr("Spatializes the %1 surround master bus into a mastered stereo binaural headphone mix using HRTF.")
			.arg(masterLayout.displayName())
		: tr("Available when the Master mixer channel uses a surround layout (4.0, 5.1, 7.1, 7.1.2)."));

	auto exportSettingsGroupBox = new QGroupBox(tr("Export settings"));
	auto exportSettingsLayout = new QVBoxLayout{exportSettingsGroupBox};
	exportSettingsLayout->setContentsMargins(theme::SpaceMD, theme::SpaceMD, theme::SpaceMD, theme::SpaceMD);
	exportSettingsLayout->setSpacing(theme::SpaceSM);
	exportSettingsLayout->addWidget(m_exportAsLoopBox);
	exportSettingsLayout->addWidget(m_exportBetweenLoopMarkersBox);
	exportSettingsLayout->addWidget(m_hrtfBinauralBox);
	exportSettingsLayout->addLayout(loopRepeatLayout);

	m_fileFormatSettingsLayout->setContentsMargins(theme::SpaceMD, theme::SpaceMD, theme::SpaceMD, theme::SpaceMD);
	m_fileFormatSettingsLayout->setSpacing(theme::SpaceSM);
	m_fileFormatSettingsLayout->addRow(m_fileFormatLabel, m_fileFormatComboBox);

	auto startCancelButtonsLayout = new QHBoxLayout{};
	startCancelButtonsLayout->setSpacing(theme::SpaceSM);
	startCancelButtonsLayout->addStretch();
	startCancelButtonsLayout->addWidget(m_cancelButton);
	startCancelButtonsLayout->addWidget(m_startButton);

	auto mainLayout = new QVBoxLayout(this);
	mainLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	mainLayout->setSpacing(theme::SpaceMD);
	mainLayout->addLayout(destLayout);
	mainLayout->addWidget(exportSettingsGroupBox);
	mainLayout->addWidget(m_fileFormatSettingsGroupBox);
	mainLayout->addStretch();
	mainLayout->addWidget(m_progressBar);
	mainLayout->addLayout(startCancelButtonsLayout);

	m_progressBar->setValue(0);
	m_loopRepeatBox->setRange(1, maxLoopRepeat);
	m_loopRepeatBox->setValue(1);
	m_loopRepeatBox->setSuffix(tr(" time(s)"));

	m_fileFormatComboBox->setCurrentIndex(-1);
	connect(m_fileFormatComboBox, qOverload<int>(&QComboBox::currentIndexChanged), this,
		&ExportProjectDialog::onFileFormatChanged);

	const auto pathExtension = QFileInfo{path}.completeSuffix().prepend(".");
	const auto pathFormat = ProjectRenderer::getFileFormatFromExtension(pathExtension);

	m_fileFormatComboBox->setCurrentIndex(std::max(0, m_fileFormatComboBox->findData(static_cast<int>(pathFormat))));
	m_bitRateComboBox->setCurrentIndex(std::max(0, m_bitRateComboBox->findData(defaultBitRate)));
	m_bitDepthComboBox->setCurrentIndex(std::max(0, m_bitDepthComboBox->findData(static_cast<int>(defaultBitDepth))));
	m_stereoModeComboBox->setCurrentIndex(
		std::max(0, m_stereoModeComboBox->findData(static_cast<int>(defaultStereoMode))));
	m_compressionLevelComboBox->setCurrentIndex(defaultCompressionLevel);

	connect(m_startButton, &QPushButton::clicked, this, &ExportProjectDialog::onStartButtonClicked);
	connect(m_cancelButton, &QPushButton::clicked, this, &ExportProjectDialog::reject);
}

void ExportProjectDialog::onFileFormatChanged(int index)
{
	if (m_mode == Mode::ExportProject)
	{
		const auto fileInfo = QFileInfo{m_path};
		const auto extension
			= ProjectRenderer::getFileExtensionFromFormat(static_cast<ProjectRenderer::ExportFileFormat>(index));
		m_path = fileInfo.path() + QDir::separator() + fileInfo.completeBaseName() + extension;
		if (auto* destEdit = findChild<QLineEdit*>(QStringLiteral("exportDestinationPath")))
		{
			const QString nativePath = QDir::toNativeSeparators(m_path);
			destEdit->setText(nativePath);
			destEdit->setToolTip(nativePath);
		}
	}

	// Remove and detach all rows after the file format row
	while (m_fileFormatSettingsLayout->rowCount() > 1)
	{
		const auto& [label, field] = m_fileFormatSettingsLayout->takeRow(1);
		label->widget()->setParent(nullptr);
		field->widget()->setParent(nullptr);
	}

	switch (static_cast<ProjectRenderer::ExportFileFormat>(index))
	{
	case ProjectRenderer::ExportFileFormat::Wave:
		m_fileFormatSettingsLayout->addRow(m_sampleRateLabel, m_sampleRateComboBox);
		m_fileFormatSettingsLayout->addRow(m_bitDepthLabel, m_bitDepthComboBox);
		break;
	case ProjectRenderer::ExportFileFormat::Flac:
		m_fileFormatSettingsLayout->addRow(m_sampleRateLabel, m_sampleRateComboBox);
		m_fileFormatSettingsLayout->addRow(m_bitDepthLabel, m_bitDepthComboBox);
		m_fileFormatSettingsLayout->addRow(m_compressionLevelLabel, m_compressionLevelComboBox);
		break;
	case ProjectRenderer::ExportFileFormat::Ogg:
		m_fileFormatSettingsLayout->addRow(m_sampleRateLabel, m_sampleRateComboBox);
		m_fileFormatSettingsLayout->addRow(m_bitRateLabel, m_bitRateComboBox);
		break;
	case ProjectRenderer::ExportFileFormat::MP3:
		m_fileFormatSettingsLayout->addRow(m_stereoModeLabel, m_stereoModeComboBox);
		m_fileFormatSettingsLayout->addRow(m_bitRateLabel, m_bitRateComboBox);
	default:
		break;
	}
}

void ExportProjectDialog::onStartButtonClicked()
{
	const auto sampleRate = static_cast<sample_rate_t>(m_sampleRateComboBox->currentData().toInt());
	const auto bitRate = static_cast<bitrate_t>(m_bitRateComboBox->currentData().toInt());
	const auto bitDepth = static_cast<OutputSettings::BitDepth>(m_bitDepthComboBox->currentData().toInt());
	const auto stereoMode = static_cast<OutputSettings::StereoMode>(m_stereoModeComboBox->currentData().toInt());
	auto outputSettings = OutputSettings{sampleRate, bitRate, bitDepth, stereoMode};

	const auto compressionLevel = m_compressionLevelComboBox->currentData().toDouble();
	outputSettings.setCompressionLevel(compressionLevel);
	outputSettings.setHrtfBinaural(m_hrtfBinauralBox->isEnabled() && m_hrtfBinauralBox->isChecked());

	const auto format = static_cast<ProjectRenderer::ExportFileFormat>(m_fileFormatComboBox->currentData().toInt());
	m_renderManager = std::make_unique<RenderManager>(outputSettings, format, m_path);
	m_startButton->setEnabled(false);

	Engine::getSong()->setExportLoop(m_exportAsLoopBox->isChecked());
	Engine::getSong()->setRenderBetweenMarkers(m_exportBetweenLoopMarkersBox->isChecked());
	Engine::getSong()->setLoopRenderCount(m_loopRepeatBox->value());

	connect(m_renderManager.get(), &RenderManager::progressChanged, m_progressBar, &QProgressBar::setValue);
	connect(m_renderManager.get(), &RenderManager::progressChanged, this, &ExportProjectDialog::updateTitleBar);
	connect(m_renderManager.get(), &RenderManager::finished, this, &QDialog::accept);

	switch (m_mode)
	{
	case Mode::ExportProject:
		m_renderManager->renderProject();
		break;
	case Mode::ExportTracks:
		m_renderManager->renderTracks();
		break;
	}
}

void ExportProjectDialog::accept()
{
	m_renderManager.reset(nullptr);
	QDialog::accept();
}

void ExportProjectDialog::reject()
{
	if (m_renderManager) { m_renderManager->abortProcessing(); }
	m_renderManager.reset(nullptr);
	QDialog::reject();
}

void ExportProjectDialog::updateTitleBar(int prog)
{
	setWindowTitle(tr("Rendering: %1%").arg(prog));
}

} // namespace mxm::gui
