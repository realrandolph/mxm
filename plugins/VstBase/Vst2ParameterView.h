/*
 * Vst2ParameterView.h - VST2 program menu helper
 *
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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

#ifndef MXM_VST2_PARAMETER_VIEW_H
#define MXM_VST2_PARAMETER_VIEW_H

#include <functional>

#include <QString>
#include <QWidget>

#include "vstbase_export.h"

class QLabel;
class QMenu;
class QObject;
class QPushButton;
class QResizeEvent;

namespace mxm
{

class Vst2Plugin;
class VstPlugin;

//! Rebuilds a VST2 program selector menu and invokes @p onSelect with the chosen index.
VSTBASE_EXPORT void populateVst2ProgramMenu(QMenu* menu, VstPlugin* plugin,
	int currentIndex, QObject* parent, std::function<void(int)> onSelect);

namespace gui
{

//! Shared preset/program control strip for VST2 instruments and effects.
class VSTBASE_EXPORT Vst2PresetBar : public QWidget
{
	Q_OBJECT
public:
	struct Options
	{
		bool showOpenPlugin = false;
		bool showPanic = false;
		bool preferVendorPrefix = false;
	};

	explicit Vst2PresetBar(Options options, QWidget* parent = nullptr);

	void setPlugin(Vst2Plugin* vst2);
	void refresh();

signals:
	void openPluginRequested();
	void panicRequested();

protected:
	void resizeEvent(QResizeEvent* event) override;

private:
	void rebuildProgramMenu();
	void updateElidedSummary();

	Options m_options;
	Vst2Plugin* m_vst2 = nullptr;
	int m_lastMenuIndex = 0;
	QString m_fullSummary;

	QLabel* m_summaryLabel = nullptr;
	QPushButton* m_prevButton = nullptr;
	QPushButton* m_nextButton = nullptr;
	QPushButton* m_selectButton = nullptr;
	QPushButton* m_loadButton = nullptr;
	QPushButton* m_saveButton = nullptr;
	QPushButton* m_panicButton = nullptr;
};

} // namespace gui

} // namespace mxm

#endif // MXM_VST2_PARAMETER_VIEW_H
