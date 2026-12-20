/*
 * LadspaMatrixControlDialog.h - Dialog for displaying and editing control port
 *                               values for LADSPA plugins in a unified grid/matrix display
 *
 * Copyright (c) 2015 Michael Gregorius <michaelgregorius/at/web[dot]de>
 * Copyright (c) 2026 MXM contributors
 *
 * This file is part of MXM (Musica ex Machina), a fork of LMMS - http://lmms.io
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

#ifndef LADSPA_MATRIX_CONTROL_DIALOG_H
#define LADSPA_MATRIX_CONTROL_DIALOG_H

#include <vector>

#include <QString>
#include <QVector>

#include "EffectControlDialog.h"
#include "MxmTypes.h"


class QGridLayout;
class QLabel;
class QWidget;

namespace mxm
{

class LadspaControl;
class LadspaControls;

namespace gui
{

class ControlLayout;
class ControlScrollArea;
class LedCheckBox;
class ParameterPanelScaffold;


class LadspaMatrixControlDialog : public EffectControlDialog
{
	Q_OBJECT
public:
	explicit LadspaMatrixControlDialog(LadspaControls* ctl);

private slots:
	void updateEffectView(LadspaControls* ctl);

private:
	struct MatrixRow
	{
		QString searchKey;
		QVector<QWidget*> widgets;
	};

	bool needsLinkColumn() const;
	void arrangeControls(QWidget* parent, QGridLayout* gridLayout);
	QWidget* createMatrixWidget();
	QWidget* createSingleChannelGridWidget();
	QWidget* createGridControlCell(LadspaControl* ladspaControl, QWidget* parent);
	void applyFilter(const QString& text);

	LadspaControls* getLadspaControls() const;
	ch_cnt_t getChannelCount() const;

	ParameterPanelScaffold* m_scaffold = nullptr;
	ControlScrollArea* m_scrollArea = nullptr;
	ControlLayout* m_singleChannelLayout = nullptr;
	LedCheckBox* m_stereoLink = nullptr;
	QLabel* m_emptyFilterLabel = nullptr;
	std::vector<MatrixRow> m_matrixRows;
};

} // namespace gui

} // namespace mxm

#endif
