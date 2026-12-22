/*
 * ProjectContextToolbarWidget.h - compact top-toolbar widget showing active
 *                                 variation, version number, and unsaved drift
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

#ifndef MXM_GUI_PROJECT_CONTEXT_TOOLBAR_WIDGET_H
#define MXM_GUI_PROJECT_CONTEXT_TOOLBAR_WIDGET_H

#include <QString>
#include <QStringList>
#include <QWidget>

#include "ProjectWorkingState.h"
#include "mxm_export.h"

class QComboBox;
class QPushButton;

namespace mxm::gui
{

//! Compact Neo-Machina toolbar group displaying the active project variation
//! and current version / unsaved-divergence indicator.
class MXM_EXPORT ProjectContextToolbarWidget : public QWidget
{
	Q_OBJECT

public:
	explicit ProjectContextToolbarWidget(QWidget* parent = nullptr);
	~ProjectContextToolbarWidget() override = default;

	void updateContext(bool hasProject,
		const QString& activeVariation,
		const QStringList& variations,
		int currentVersionNumber,
		const NetChangeSummary& netChanges);

signals:
	void variationSwitchRequested(const QString& variationName);
	void newVariationRequested();
	void historyRequested();

private:
	void onVariationComboActivated(int index);
	void restoreActiveVariationSelection();

	QComboBox* m_variationCombo = nullptr;
	QPushButton* m_versionButton = nullptr;
	QString m_activeVariation;
	bool m_hasProject = false;
};

} // namespace mxm::gui

#endif // MXM_GUI_PROJECT_CONTEXT_TOOLBAR_WIDGET_H
