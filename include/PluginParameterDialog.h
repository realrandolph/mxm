/*
 * PluginParameterDialog.h - Generic parameter control surface for bridge plugins (#46)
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

#ifndef MXM_GUI_PLUGIN_PARAMETER_DIALOG_H
#define MXM_GUI_PLUGIN_PARAMETER_DIALOG_H

#include <vector>

#include <QDialog>
#include <QString>

#include "mxm_export.h"

class QLabel;
class QLineEdit;
class QTimer;

namespace mxm
{

class MxmPluginBridge;

namespace gui
{

//! VeSTige-style generic control dialog exposing every automatable parameter of
//! an MxmPluginBridge using native MXM controls (Knob, LedCheckBox, LcdSpinBox).
//! Supports search filtering, formatted unit readouts, live bidirectional sync
//! with native plugin editors, and MXM automation / MIDI-learn bindings.
class MXM_EXPORT PluginParameterDialog : public QDialog
{
	Q_OBJECT
public:
	explicit PluginParameterDialog(MxmPluginBridge* bridge, const QString& pluginTitle, QWidget* parent = nullptr);
	~PluginParameterDialog() override = default;

protected:
	void showEvent(QShowEvent* event) override;
	void hideEvent(QHideEvent* event) override;

private:
	struct Entry
	{
		int paramIndex = -1;
		QString searchKey;
		QWidget* card = nullptr;
		QLabel* valueLabel = nullptr;
	};

	void applyFilter(const QString& filter);
	void refreshValues();

	MxmPluginBridge* m_bridge = nullptr;
	QLineEdit* m_searchEdit = nullptr;
	QLabel* m_countLabel = nullptr;
	QTimer* m_syncTimer = nullptr;
	std::vector<Entry> m_entries;
};

} // namespace gui
} // namespace mxm

#endif // MXM_GUI_PLUGIN_PARAMETER_DIALOG_H
