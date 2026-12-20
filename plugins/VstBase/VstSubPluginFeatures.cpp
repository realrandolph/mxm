/*
 * VstSubPluginFeatures.cpp - derivation from
 *                            Plugin::Descriptor::SubPluginFeatures for
 *                            hosting VST-plugins
 *
 * Copyright (c) 2006-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <QCoreApplication>
#include <QFileInfo>
#include <QLabel>

#include "VstSubPluginFeatures.h"
#include "Vst2Manager.h"

namespace mxm
{

namespace
{

QString displayNameForEntry(const Vst2Manager::Entry* entry, const QString& file)
{
	return (entry != nullptr && !entry->name.isEmpty())
		? entry->name : QFileInfo(file).baseName();
}

} // namespace

VstSubPluginFeatures::VstSubPluginFeatures(Plugin::Type type)
	: SubPluginFeatures(type)
{
	// Ensure the VST2 catalog provider is registered as soon as a VST host
	// descriptor is loaded.
	Vst2Manager::instance();
}

void VstSubPluginFeatures::fillDescriptionWidget(QWidget* parent, const Key* key) const
{
	if (key == nullptr)
	{
		return;
	}

	const QString file = key->attributes.value(QStringLiteral("file"));
	const auto entry = Vst2Manager::instance().entryForFile(file);
	const auto addLabel = [&](const QString& text) {
		auto* label = new QLabel(text, parent);
		label->setWordWrap(true);
	};
	const QString name = file.isEmpty()
		? key->name
		: displayNameForEntry(entry ? &*entry : nullptr, file);
	addLabel(QWidget::tr("Name: ") + name);
	if (entry && !entry->vendor.isEmpty())
	{
		addLabel(QWidget::tr("Vendor: ") + entry->vendor);
	}
	addLabel(QWidget::tr("File: ") + file);
	if (entry && entry->valid)
	{
		addLabel(QWidget::tr("Channels: %1 in / %2 out")
			.arg(entry->inputCount).arg(entry->outputCount));
	}
}

void VstSubPluginFeatures::listSubPluginKeys(const Plugin::Descriptor* desc,
	KeyList& kl) const
{
	Vst2Manager& manager = Vst2Manager::instance();
	manager.ensureStarted();
	for (const Vst2Manager::Entry& entry : manager.entries())
	{
		if (!entry.valid || entry.file.isEmpty())
		{
			continue;
		}
		if ((m_type == Plugin::Type::Instrument && !entry.isSynth)
			|| (m_type == Plugin::Type::Effect && entry.isSynth))
		{
			continue;
		}

		kl.push_back(Key(desc, displayNameForEntry(&entry, entry.file),
			Key::AttributeMap{{QStringLiteral("file"), entry.file}}));
	}
}

QString VstSubPluginFeatures::displayName(const Key& key) const
{
	const QString file = key.attributes.value(QStringLiteral("file"));
	if (file.isEmpty())
	{
		return key.name;
	}

	const auto entry = Vst2Manager::instance().entryForFile(file);
	return displayNameForEntry(entry ? &*entry : nullptr, file);
}

QString VstSubPluginFeatures::description(const Key& key) const
{
	const QString file = key.attributes.value(QStringLiteral("file"));
	if (file.isEmpty())
	{
		return key.name;
	}

	const auto entry = Vst2Manager::instance().entryForFile(file);
	if (!entry)
	{
		return QFileInfo(file).baseName() + QStringLiteral(" — ") + file;
	}

	const QString name = displayNameForEntry(&*entry, file);
	const QString kind = entry->isSynth
		? QCoreApplication::translate("VstSubPluginFeatures", "Instrument")
		: QCoreApplication::translate("VstSubPluginFeatures", "Effect");

	QString text = name;
	if (!entry->vendor.isEmpty())
	{
		text += QStringLiteral(" (") + entry->vendor + QLatin1Char(')');
	}
	text += QStringLiteral(" — ") + kind;
	if (!entry->product.isEmpty() && entry->product != name)
	{
		text += QStringLiteral(", ") + entry->product;
	}
	text += QCoreApplication::translate("VstSubPluginFeatures",
		", %1 in / %2 out").arg(entry->inputCount).arg(entry->outputCount);
	text += QStringLiteral(" — ") + file;
	if (!entry->valid && !entry->diagnostic.isEmpty())
	{
		text += QStringLiteral(" — ") + entry->diagnostic;
	}
	return text;
}

} // namespace mxm
