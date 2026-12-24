/*
 * WorkingStateStatusWidget.h - compact status-bar badge for project working state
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

#ifndef MXM_GUI_WORKING_STATE_STATUS_WIDGET_H
#define MXM_GUI_WORKING_STATE_STATUS_WIDGET_H

#include <QPushButton>

#include "mxm_export.h"
#include "ProjectWorkingState.h"

namespace mxm::gui
{

//! Status-bar indicator showing working-state durability and unpublished changes.
class MXM_EXPORT WorkingStateStatusWidget : public QPushButton
{
	Q_OBJECT

public:
	explicit WorkingStateStatusWidget(ProjectWorkingState* workingState = nullptr, QWidget* parent = nullptr);
	~WorkingStateStatusWidget() override = default;

	void setWorkingState(ProjectWorkingState* workingState);
	void updateFromStatus(const WorkingStateStatus& status);
	void showNetChangesDialog();

private:
	void applyPresentation(const WorkingStateStatus& status);

	ProjectWorkingState* m_workingState = nullptr;
	WorkingStateStatus m_lastStatus;
};

} // namespace mxm::gui

#endif // MXM_GUI_WORKING_STATE_STATUS_WIDGET_H
