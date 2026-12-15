/*
 * LadspaMatrixControlDialog.cpp - Dialog for displaying and editing control port
 *                                 values for LADSPA plugins in a unified grid/matrix display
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


#include <QAction>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpacerItem>
#include <QVBoxLayout>

#include "ControlLayout.h"
#include "FontHelper.h"
#include "Knob.h"
#include "LadspaBase.h"
#include "LadspaControl.h"
#include "LadspaControls.h"
#include "LadspaMatrixControlDialog.h"
#include "LadspaWidgetFactory.h"
#include "LedCheckBox.h"
#include "TempoSyncKnob.h"
#include "embed.h"


namespace mxm::gui
{

namespace
{
constexpr int SearchThreshold = 6;
constexpr int MaxLabelWidthPx = 80;
}

LadspaMatrixControlDialog::LadspaMatrixControlDialog(LadspaControls* ladspaControls) :
	EffectControlDialog(ladspaControls)
{
	auto* mainLayout = new QVBoxLayout(this);
	mainLayout->setContentsMargins(6, 6, 6, 4);
	mainLayout->setSpacing(6);

	auto* headerLayout = new QHBoxLayout();
	headerLayout->setContentsMargins(0, 0, 0, 0);
	headerLayout->setSpacing(6);

	m_searchEdit = new QLineEdit(this);
	m_searchEdit->setPlaceholderText(tr("Filter controls..."));
	m_searchEdit->setClearButtonEnabled(true);
	m_searchEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);
	m_searchEdit->setFont(adjustedToPixelSize(m_searchEdit->font(), SMALL_FONT_SIZE));
	m_searchEdit->setMinimumWidth(110);
	m_searchEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	m_searchEdit->setToolTip(tr("Filter visible plugin parameters by name"));
	m_searchEdit->setAccessibleName(tr("Filter plugin controls"));
	connect(m_searchEdit, &QLineEdit::textChanged, this, &LadspaMatrixControlDialog::applyFilter);

	m_headerSpacer = new QWidget(this);
	m_headerSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
	m_headerSpacer->setFixedHeight(0);

	headerLayout->addWidget(m_searchEdit, 1);
	headerLayout->addWidget(m_headerSpacer, 1);

	if (getChannelCount() > 1)
	{
		m_stereoLink = new LedCheckBox(tr("Link Channels"), this, QString(), LedCheckBox::LedColor::Green, false);
		m_stereoLink->setModel(&ladspaControls->m_stereoLinkModel);
		m_stereoLink->setToolTip(tr("Link controls across all audio channels"));
		m_stereoLink->setAccessibleName(tr("Link channels"));
		headerLayout->addWidget(m_stereoLink, 0, Qt::AlignVCenter);
	}

	mainLayout->addLayout(headerLayout, 0);

	m_scrollArea = new ControlScrollArea(this);
	mainLayout->addWidget(m_scrollArea, 1);

	updateEffectView(ladspaControls);
}

bool LadspaMatrixControlDialog::needsLinkColumn() const
{
	LadspaControls* ladspaControls = getLadspaControls();

	ch_cnt_t const channelCount = getChannelCount();
	for (ch_cnt_t i = 0; i < channelCount; ++i)
	{
		auto const& currentControls = ladspaControls->m_controls[i];
		for (auto ladspaControl : currentControls)
		{
			if (ladspaControl->m_link)
			{
				return true;
			}
		}
	}

	return false;
}

QWidget* LadspaMatrixControlDialog::createGridControlCell(LadspaControl* ladspaControl, QWidget* parent)
{
	auto const* port = ladspaControl->port();
	const QString name = port->name;
	const QFont labelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const QString shortLabel = QFontMetrics(labelFont).elidedText(name, Qt::ElideRight, MaxLabelWidthPx);

	auto* box = new QWidget(parent);
	box->setToolTip(name);
	auto* boxLayout = new QHBoxLayout(box);
	boxLayout->setContentsMargins(2, 2, 2, 2);
	boxLayout->setSpacing(2);

	switch (port->data_type)
	{
	case BufferDataType::Toggled:
	{
		auto* wrap = new QWidget(box);
		auto* vbox = new QVBoxLayout(wrap);
		vbox->setContentsMargins(0, 0, 0, 0);
		vbox->setSpacing(3);

		auto* toggle = new LedCheckBox(QString(), wrap, name, LedCheckBox::LedColor::Green, false);
		toggle->setModel(ladspaControl->toggledModel());
		toggle->setToolTip(name);
		toggle->setAccessibleName(name);

		auto* lbl = new QLabel(shortLabel, wrap);
		lbl->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
		lbl->setFont(labelFont);
		lbl->setToolTip(name);

		vbox->addWidget(toggle, 0, Qt::AlignHCenter);
		vbox->addWidget(lbl, 0, Qt::AlignHCenter);
		boxLayout->addWidget(wrap, 0, Qt::AlignCenter);
		break;
	}

	case BufferDataType::Time:
	{
		auto* knob = new TempoSyncKnob(KnobType::Bright26, shortLabel, box, Knob::LabelRendering::WidgetFont, name);
		knob->setFont(labelFont);
		knob->setLabel(shortLabel);
		knob->setModel(ladspaControl->tempoSyncKnobModel());
		knob->setHintText(name + QStringLiteral(": "), QString());
		knob->setToolTip(name);
		knob->setAccessibleName(name);
		boxLayout->addWidget(knob, 0, Qt::AlignCenter);
		break;
	}

	case BufferDataType::Integer:
	case BufferDataType::Enum:
	case BufferDataType::Floating:
	{
		auto* knob = new Knob(KnobType::Bright26, shortLabel, SMALL_FONT_SIZE, box, name);
		knob->setModel(ladspaControl->knobModel());
		knob->setHintText(name + QStringLiteral(": "), QString());
		knob->setToolTip(name);
		knob->setAccessibleName(name);
		boxLayout->addWidget(knob, 0, Qt::AlignCenter);
		break;
	}

	default:
	{
		auto* lbl = new QLabel(tr("%1 (unsupported)").arg(shortLabel), box);
		lbl->setFont(labelFont);
		boxLayout->addWidget(lbl, 0, Qt::AlignCenter);
		break;
	}
	}

	return box;
}

QWidget* LadspaMatrixControlDialog::createSingleChannelGridWidget()
{
	LadspaControls* ladspaControls = getLadspaControls();
	auto* container = new QWidget(m_scrollArea);
	container->setFocusPolicy(Qt::StrongFocus);
	m_singleChannelLayout = new ControlLayout(container);

	if (ladspaControls && !ladspaControls->m_controls.isEmpty())
	{
		auto const& controls = ladspaControls->m_controls[0];
		int idx = 0;
		for (auto* ladspaControl : controls)
		{
			QWidget* cell = createGridControlCell(ladspaControl, container);
			cell->setObjectName(QStringLiteral("%1_%2")
				.arg(idx++, 4, 10, QLatin1Char('0'))
				.arg(ladspaControl->port()->name));
			m_singleChannelLayout->addWidget(cell);
		}
	}

	return container;
}

void LadspaMatrixControlDialog::arrangeControls(QWidget* parent, QGridLayout* gridLayout)
{
	LadspaControls* ladspaControls = getLadspaControls();
	m_matrixRows.clear();

	int const headerRow = 0;
	int const linkColumn = 0;

	bool const linkColumnNeeded = needsLinkColumn();
	if (linkColumnNeeded)
	{
		gridLayout->addWidget(new QLabel("<b>" + tr("Link") + "</b>", parent), headerRow, linkColumn, Qt::AlignHCenter);
		gridLayout->setColumnStretch(linkColumn, 0);
	}

	int const channelStartColumn = linkColumnNeeded ? 1 : 0;
	gridLayout->setRowStretch(0, 0);

	int maxRow = 0;
	ch_cnt_t const numberOfChannels = getChannelCount();
	if (numberOfChannels > 0)
	{
		m_matrixRows.resize(static_cast<std::size_t>(ladspaControls->m_controls[0].size()));
	}

	for (ch_cnt_t i = 0; i < numberOfChannels; ++i)
	{
		int currentChannelColumn = channelStartColumn + i;
		gridLayout->setColumnStretch(currentChannelColumn, 1);

		gridLayout->addWidget(new QLabel("<b>" + tr("Channel %1").arg(QString::number(i + 1)) + "</b>", parent), headerRow, currentChannelColumn, Qt::AlignHCenter);

		int currentRow = 1;
		if (i == 0)
		{
			gridLayout->setRowStretch(currentRow, 0);
		}

		auto const& currentControls = ladspaControls->m_controls[i];
		int rowIdx = 0;
		for (auto ladspaControl : currentControls)
		{
			auto& rowMeta = m_matrixRows[static_cast<std::size_t>(rowIdx)];
			if (i == 0)
			{
				rowMeta.searchKey = ladspaControl->port()->name.toLower();
			}

			if (i == 0 && ladspaControl->m_link)
			{
				auto* linkCheckBox = new LedCheckBox("", parent, "", LedCheckBox::LedColor::Green);
				linkCheckBox->setModel(&ladspaControl->m_linkEnabledModel);
				linkCheckBox->setToolTip(tr("Link channels"));
				gridLayout->addWidget(linkCheckBox, currentRow, linkColumn, Qt::AlignHCenter);
				rowMeta.widgets.append(linkCheckBox);
			}

			QWidget* controlWidget = LadspaWidgetFactory::createWidget(ladspaControl, parent);
			if (controlWidget)
			{
				gridLayout->addWidget(controlWidget, currentRow, currentChannelColumn);
				rowMeta.widgets.append(controlWidget);
			}

			maxRow = std::max(maxRow, currentRow);
			++currentRow;
			++rowIdx;
		}
	}

	auto* spacer = new QSpacerItem(0, 0, QSizePolicy::MinimumExpanding, QSizePolicy::MinimumExpanding);
	gridLayout->addItem(spacer, maxRow + 1, 0);
}

QWidget* LadspaMatrixControlDialog::createMatrixWidget()
{
	auto* widget = new QWidget(m_scrollArea);
	auto* gridLayout = new QGridLayout(widget);
	gridLayout->setContentsMargins(4, 4, 4, 4);
	gridLayout->setSpacing(6);
	widget->setLayout(gridLayout);

	arrangeControls(widget, gridLayout);

	return widget;
}

void LadspaMatrixControlDialog::applyFilter(const QString& text)
{
	if (m_singleChannelLayout)
	{
		m_singleChannelLayout->setFilterText(text);
	}
	else
	{
		const QString needle = text.trimmed().toLower();
		for (const auto& row : m_matrixRows)
		{
			const bool match = needle.isEmpty() || row.searchKey.contains(needle);
			for (QWidget* w : row.widgets)
			{
				if (w) { w->setVisible(match); }
			}
		}
	}
	if (m_scrollArea)
	{
		m_scrollArea->updateGeometry();
	}
}

void LadspaMatrixControlDialog::updateEffectView(LadspaControls* ladspaControls)
{
	m_effectControls = ladspaControls;
	m_singleChannelLayout = nullptr;
	m_matrixRows.clear();

	const ch_cnt_t channels = getChannelCount();
	const int perChannelControls = (channels > 0 && !ladspaControls->m_controls.isEmpty())
		? ladspaControls->m_controls[0].size()
		: 0;
	const bool showSearch = perChannelControls >= SearchThreshold;
	if (m_searchEdit) { m_searchEdit->setVisible(showSearch); }
	if (m_headerSpacer) { m_headerSpacer->setVisible(!showSearch); }

	QWidget* content = (channels <= 1) ? createSingleChannelGridWidget() : createMatrixWidget();
	m_scrollArea->setWidget(content);

	if (m_searchEdit && !m_searchEdit->text().isEmpty())
	{
		applyFilter(m_searchEdit->text());
	}

	if (channels > 1 && m_stereoLink != nullptr)
	{
		m_stereoLink->setModel(&ladspaControls->m_stereoLinkModel);
	}

	connect(ladspaControls, &LadspaControls::effectModelChanged,
		this, &LadspaMatrixControlDialog::updateEffectView,
		static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::UniqueConnection));
}

LadspaControls* LadspaMatrixControlDialog::getLadspaControls() const
{
	return dynamic_cast<LadspaControls*>(m_effectControls);
}

ch_cnt_t LadspaMatrixControlDialog::getChannelCount() const
{
	return getLadspaControls()->m_processors;
}

} // namespace mxm::gui
