/*
 * PluginBusRoutingView.cpp - editor for native plugin bus assignments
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
 * You should have received a copy of the GNU General Public License along
 * with this program (see COPYING); if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 *
 */

#include "PluginBusRoutingView.h"

#include <algorithm>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include "Engine.h"
#include "Mixer.h"
#include "MxmPluginBridge.h"
#include "Plugin.h"
#include "PluginBusRouting.h"
#include "Song.h"

namespace mxm::gui
{

namespace
{

class MappingDialog : public QDialog
{
public:
	MappingDialog(QWidget* parent, const QString& title, const QString& descriptionText,
		int sourceChannels, int destinationChannels, const AudioChannelMapping& current)
		: QDialog(parent)
	{
		setWindowTitle(title);
		auto* layout = new QVBoxLayout(this);
		auto* description = new QLabel(descriptionText, this);
		description->setWordWrap(true);
		layout->addWidget(description);

		m_table = new QTableWidget(0, 3, this);
		m_table->setHorizontalHeaderLabels(
			{QObject::tr("Source"), QObject::tr("Destination"), QObject::tr("Gain")});
		m_table->horizontalHeader()->setStretchLastSection(true);
		m_table->verticalHeader()->setVisible(false);
		m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
		layout->addWidget(m_table);

		auto* rowButtons = new QHBoxLayout;
		auto* add = new QPushButton(QObject::tr("Add connection"), this);
		auto* remove = new QPushButton(QObject::tr("Remove selected"), this);
		rowButtons->addWidget(add);
		rowButtons->addWidget(remove);
		rowButtons->addStretch();
		layout->addLayout(rowButtons);
		connect(add, &QPushButton::clicked, this,
			[this, sourceChannels, destinationChannels]
			{
				addRow(sourceChannels, destinationChannels, 0, 0, 1.0f);
			});
		connect(remove, &QPushButton::clicked, this, [this]
		{
			if (m_table->currentRow() >= 0) { m_table->removeRow(m_table->currentRow()); }
		});

		auto* buttons = new QDialogButtonBox(
			QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
		layout->addWidget(buttons);

		if (current.isExplicit())
		{
			for (const auto& connection : current.connections())
			{
				addRow(sourceChannels, destinationChannels,
					connection.source, connection.destination, connection.gain);
			}
		}
		else
		{
			const auto channels = std::min(sourceChannels, destinationChannels);
			for (int channel = 0; channel < channels; ++channel)
			{
				addRow(sourceChannels, destinationChannels, channel, channel, 1.0f);
			}
		}
	}

	auto mapping() const -> AudioChannelMapping
	{
		std::vector<AudioChannelMapping::Connection> connections;
		for (int row = 0; row < m_table->rowCount(); ++row)
		{
			connections.push_back({
				static_cast<ch_cnt_t>(sourceBox(row)->value()),
				static_cast<ch_cnt_t>(destinationBox(row)->value()),
				static_cast<float>(gainBox(row)->value())});
		}
		AudioChannelMapping mapping;
		mapping.setConnections(std::move(connections));
		return mapping;
	}

private:
	void addRow(int sourceChannels, int destinationChannels,
		int source, int destination, float gain)
	{
		const auto row = m_table->rowCount();
		m_table->insertRow(row);
		auto* sourceBox = new QSpinBox(m_table);
		sourceBox->setRange(0, std::max(0, sourceChannels - 1));
		sourceBox->setValue(source);
		m_table->setCellWidget(row, 0, sourceBox);
		auto* destinationBox = new QSpinBox(m_table);
		destinationBox->setRange(0, std::max(0, destinationChannels - 1));
		destinationBox->setValue(destination);
		m_table->setCellWidget(row, 1, destinationBox);
		auto* gainBox = new QDoubleSpinBox(m_table);
		gainBox->setRange(-4.0, 4.0);
		gainBox->setDecimals(3);
		gainBox->setSingleStep(0.1);
		gainBox->setValue(gain);
		m_table->setCellWidget(row, 2, gainBox);
	}

	auto sourceBox(int row) const -> QSpinBox*
	{
		return qobject_cast<QSpinBox*>(m_table->cellWidget(row, 0));
	}
	auto destinationBox(int row) const -> QSpinBox*
	{
		return qobject_cast<QSpinBox*>(m_table->cellWidget(row, 1));
	}
	auto gainBox(int row) const -> QDoubleSpinBox*
	{
		return qobject_cast<QDoubleSpinBox*>(m_table->cellWidget(row, 2));
	}

	QTableWidget* m_table = nullptr;
};

struct RouteRow
{
	bridge::AudioBusInfo info;
	bridge::BusDirection direction;
	QComboBox* channel = nullptr;
	QDoubleSpinBox* amount = nullptr;
	QPushButton* mapping = nullptr;
	AudioChannelMapping channelMapping;
};

} // namespace


auto editAudioChannelMapping(QWidget* parent, const QString& title,
	const QString& description, int sourceChannels, int destinationChannels,
	const AudioChannelMapping& current) -> std::optional<AudioChannelMapping>
{
	MappingDialog editor(parent, title, description, sourceChannels, destinationChannels, current);
	if (editor.exec() != QDialog::Accepted) { return std::nullopt; }
	return editor.mapping();
}


void showPluginBusRoutingDialog(QWidget* parent, Plugin* plugin)
{
	if (!plugin) { return; }
	auto* bridge = plugin->pluginBridge();
	if (!bridge) { return; }
	auto* mixer = Engine::mixer();
	if (!mixer) { return; }

	const auto& current = plugin->pluginBusRoutes();
	const bool includeMainInput = plugin->allowsMainInputRoute();

	QDialog dialog(parent);
	dialog.setWindowTitle(QObject::tr("Plugin bus routing"));
	auto* layout = new QVBoxLayout(&dialog);
	auto* description = new QLabel(includeMainInput
		? QObject::tr(
			"Connect the main and auxiliary plugin inputs from mixer channels, "
			"and route auxiliary plugin outputs into mixer channels. The main "
			"output is already connected to the hosting track or mixer channel.")
		: QObject::tr(
			"Connect auxiliary plugin inputs (sidechains) from mixer channels, and "
			"route auxiliary plugin outputs into mixer channels. Main plugin I/O is "
			"already connected to the hosting track or mixer channel."), &dialog);
	description->setWordWrap(true);
	layout->addWidget(description);
	const auto limitations = bridge->audioBusLimitations();
	if (!limitations.isEmpty())
	{
		auto* warning = new QLabel(limitations.join(QLatin1Char('\n')), &dialog);
		warning->setWordWrap(true);
		layout->addWidget(warning);
	}

	auto* table = new QTableWidget(0, 5, &dialog);
	table->setHorizontalHeaderLabels({
		QObject::tr("Bus"), QObject::tr("Direction"), QObject::tr("Mixer channel"),
		QObject::tr("Amount"), QObject::tr("Channel mapping")});
	table->horizontalHeader()->setStretchLastSection(true);
	table->verticalHeader()->setVisible(false);
	layout->addWidget(table);

	std::vector<RouteRow> rows;
	const auto addBuses = [&](bridge::BusDirection direction, const QString& directionName)
	{
		for (int index = 0; index < bridge->audioBusCount(direction); ++index)
		{
			bridge::AudioBusInfo info;
			const bool mainInput = includeMainInput
				&& direction == bridge::BusDirection::Input;
			if (!bridge->audioBusInfo(direction, index, info)
				|| (info.isMain && !mainInput) || info.channels <= 0)
			{
				continue;
			}

			const auto row = table->rowCount();
			table->insertRow(row);
			auto* busItem = new QTableWidgetItem(
				QStringLiteral("%1 (%2 ch)").arg(info.name).arg(info.channels));
			busItem->setToolTip(info.id);
			table->setItem(row, 0, busItem);
			table->setItem(row, 1, new QTableWidgetItem(directionName));

			auto* channel = new QComboBox(table);
			channel->addItem(QObject::tr("Not assigned"), -1);
			for (int channelIndex = 0; channelIndex < mixer->numChannels(); ++channelIndex)
			{
				channel->addItem(QStringLiteral("%1: %2").arg(channelIndex)
					.arg(mixer->mixerChannel(channelIndex)->m_name), channelIndex);
			}
			const auto* existing = current.find(direction, info.id);
			const auto selected = existing ? static_cast<int>(existing->channel) : -1;
			const auto comboIndex = channel->findData(selected);
			channel->setCurrentIndex(comboIndex >= 0 ? comboIndex : 0);
			table->setCellWidget(row, 2, channel);

			auto* amount = new QDoubleSpinBox(table);
			amount->setRange(-4.0, 4.0);
			amount->setDecimals(3);
			amount->setSingleStep(0.1);
			amount->setValue(existing ? existing->amount : 1.0f);
			amount->setEnabled(existing != nullptr);
			table->setCellWidget(row, 3, amount);

			QString mappingText = QObject::tr("Automatic");
			if (existing && existing->mapping.isExplicit())
			{
				mappingText = QObject::tr("Explicit (%1)")
					.arg(existing->mapping.connections().size());
			}
			auto* mapping = new QPushButton(mappingText, table);
			mapping->setEnabled(selected >= 0);
			if (existing && !existing->error.isEmpty()) { mapping->setToolTip(existing->error); }
			table->setCellWidget(row, 4, mapping);

			QObject::connect(channel, qOverload<int>(&QComboBox::currentIndexChanged), amount,
				[channel, amount, mapping]
				{
					const bool assigned = channel->currentData().toInt() >= 0;
					amount->setEnabled(assigned);
					mapping->setEnabled(assigned);
				});
			QObject::connect(mapping, &QPushButton::clicked, table,
				[&, row, mapping, direction = direction, info = info, channel]
				{
					const auto channelIndex = channel->currentData().toInt();
					if (channelIndex < 0) { return; }
					auto* channelObject = mixer->mixerChannel(static_cast<mix_ch_t>(channelIndex));
					const auto sourceLayout = direction == bridge::BusDirection::Input
						? channelObject->channelLayout() : info.layout;
					const auto destinationLayout = direction == bridge::BusDirection::Input
						? info.layout : channelObject->channelLayout();
					const auto edited = editAudioChannelMapping(&dialog,
						QObject::tr("Plugin bus channel mapping"),
						QObject::tr(
							"Map source channels to destination channels. Leave the table empty "
							"to silence this route; cancel to keep the automatic layout conversion."),
						sourceLayout.channels(), destinationLayout.channels(),
						rows[static_cast<std::size_t>(row)].channelMapping);
					if (!edited) { return; }
					rows[static_cast<std::size_t>(row)].channelMapping = *edited;
					mapping->setText(QObject::tr("Explicit (%1)")
						.arg(rows[static_cast<std::size_t>(row)].channelMapping.connections().size()));
				});
			rows.push_back({info, direction, channel, amount, mapping,
				existing ? existing->mapping : AudioChannelMapping{}});
		}
	};
	addBuses(bridge::BusDirection::Input, QObject::tr("Input / sidechain"));
	addBuses(bridge::BusDirection::Output, QObject::tr("Output / auxiliary"));

	std::vector<PluginBusRoute> unavailable;
	for (const PluginBusRoute& route : current.routes())
	{
		bridge::AudioBusInfo info;
		const bool found = bridge->audioBusInfoById(route.direction, route.busId, info);
		const bool acceptedMainInput = found && includeMainInput
			&& route.direction == bridge::BusDirection::Input && info.isMain;
		if (!found || (info.isMain && !acceptedMainInput))
		{
			unavailable.push_back(route);
		}
	}
	if (!unavailable.empty())
	{
		auto* unavailableLabel = new QLabel(QObject::tr(
			"%1 saved assignment(s) refer to plugin buses or main buses that are "
			"not available in this instance. They contribute no audio and can be "
			"removed below.").arg(static_cast<int>(unavailable.size())), &dialog);
		unavailableLabel->setWordWrap(true);
		layout->addWidget(unavailableLabel);
		auto* removeUnavailable = new QPushButton(
			QObject::tr("Remove unavailable assignments"), &dialog);
		layout->addWidget(removeUnavailable);
		QObject::connect(removeUnavailable, &QPushButton::clicked, &dialog,
			[&unavailable, plugin, &dialog]
			{
				for (const PluginBusRoute& route : unavailable)
				{
					if (!plugin->removePluginBusRoute(route.direction, route.busId).isEmpty())
					{
						return;
					}
				}
				if (auto* song = Engine::getSong()) { song->setModified(); }
				dialog.accept();
			});
	}

	auto* buttons = new QDialogButtonBox(
		QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]
	{
		for (const RouteRow& row : rows)
		{
			const auto channel = row.channel->currentData().toInt();
			const auto* existing = current.find(row.direction, row.info.id);
			if (channel < 0)
			{
				if (existing)
				{
					if (!plugin->removePluginBusRoute(row.direction, row.info.id).isEmpty())
					{
						return;
					}
					if (auto* song = Engine::getSong()) { song->setModified(); }
				}
				continue;
			}

			PluginBusRoute route;
			route.direction = row.direction;
			route.busId = row.info.id;
			route.channel = static_cast<mix_ch_t>(channel);
			route.amount = static_cast<float>(row.amount->value());
			route.mapping = row.channelMapping;
			const auto error = plugin->setPluginBusRoute(route);
			if (!error.isEmpty())
			{
				QMessageBox::warning(&dialog, QObject::tr("Invalid plugin bus route"), error);
				return;
			}
		}
		if (auto* song = Engine::getSong()) { song->setModified(); }
		dialog.accept();
	});
	layout->addWidget(buttons);
	dialog.exec();
}

} // namespace mxm::gui
