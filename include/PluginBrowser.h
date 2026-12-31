/*
 * PluginBrowser.h - include file for PluginBrowser
 *
 * Copyright (c) 2005-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_GUI_PLUGIN_BROWSER_H
#define MXM_GUI_PLUGIN_BROWSER_H

#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QPixmap>
#include <QPoint>
#include <QVector>

#include "SideBarWidget.h"
#include "Plugin.h"
#include "PluginGrouping.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QTimer;
class QToolButton;
class QTreeWidget;

namespace mxm
{
class PlayHandle;
}

namespace mxm::gui
{

class PluginBrowser;

namespace plugin_tree
{

using Key = Plugin::Descriptor::SubPluginFeatures::Key;

//! Catalog vendor metadata indexed by catalog entry id.
QHash<QString, QString> catalogVendorLookup();

struct DescriptorPlugins
{
	Plugin::Descriptor::SubPluginFeatures::KeyList keys;
	QVector<PluginGroupEntry> entries;
};

//! Collects leaf keys and group entries for a plain or sub-plugin descriptor.
DescriptorPlugins collectDescriptorPlugins(const Plugin::Descriptor* desc,
	const QHash<QString, QString>& vendors, const QString& nativeLabel);

//! Recursively renders grouped plugin nodes into a Qt item tree.
template <typename Parent, typename AddItem, typename AddBranch>
void renderTree(const QVector<PluginTreeNode>& nodes, Parent parent,
	AddItem&& addItem, AddBranch&& addBranch)
{
	for (const PluginTreeNode& node : nodes)
	{
		if (node.kind == PluginTreeNode::Kind::Item) { addItem(parent, node); }
		else { renderTree(node.children, addBranch(parent, node), addItem, addBranch); }
	}
}

} // namespace plugin_tree


class PresetItemWidget : public QWidget
{
	Q_OBJECT
public:
	enum class Kind
	{
		Xpf,
		Xiz,
		Vst3Preset,
		FxpPatch,
		GenericVendorPreset
	};

	PresetItemWidget(const QString& name, const QString& filePath,
		Kind kind, const Plugin::Descriptor::SubPluginFeatures::Key& pluginKey,
		PluginBrowser* browser, QWidget* parent);
	QString name() const { return m_name; }
	QString filePath() const { return m_filePath; }
	Kind kind() const { return m_kind; }
	void openInNewInstrumentTrack();

protected:
	void enterEvent(QEnterEvent* event) override;
	void leaveEvent(QEvent* event) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void mouseDoubleClickEvent(QMouseEvent* event) override;
	void paintEvent(QPaintEvent* event) override;
	void contextMenuEvent(QContextMenuEvent* event) override;

private:
	QString m_name;
	QString m_filePath;
	Kind m_kind = Kind::Xpf;
	Plugin::Descriptor::SubPluginFeatures::Key m_pluginKey;
	QPixmap m_icon;
	PluginBrowser* m_browser = nullptr;
	QPoint m_pressPos;
	bool m_mousePressed = false;
	bool m_dragStarted = false;
	bool m_mouseOver = false;
};


class PluginBrowser : public SideBarWidget
{
	Q_OBJECT
public:
	PluginBrowser( QWidget * _parent );
	~PluginBrowser() override = default;
	void populatePlugins();

	//! Opens the unified cross-format plugin diagnostics and rescan dialog.
	static void showDiagnosticsDialog(QWidget* parent);

	//! Previews an instrument with its default configuration (safe no-op for unsupported/remote plugins).
	void previewInstrument(const Plugin::Descriptor::SubPluginFeatures::Key& key);

	//! Previews a saved `.xpf` or `.xiz` preset file.
	void previewPreset(const QString& presetFilePath);

	//! Previews a preset file with explicit kind and owning plugin key (supports `.xpf`, `.xiz`, `.vstpreset`).
	void previewPreset(const QString& presetFilePath, PresetItemWidget::Kind kind,
		const Plugin::Descriptor::SubPluginFeatures::Key& key);

	//! Updates the bottom preview bar selection for an instrument.
	void selectPreviewInstrument(const Plugin::Descriptor::SubPluginFeatures::Key& key);

	//! Updates the bottom preview bar selection for a preset.
	void selectPreviewPreset(const QString& name, const QString& filePath,
		PresetItemWidget::Kind kind, const Plugin::Descriptor::SubPluginFeatures::Key& key);

	//! Stops any currently playing preview and debounces previewing the selected item.
	void schedulePreview();

	//! Stops any currently running browser preview handle.
	void stopPreview();

protected:
	void hideEvent(QHideEvent* event) override;

private slots:
	void onFilterChanged( const QString & filter );
	void addPluginFolder();
	void managePresetFolders();
	void rescanPlugins();
	void openDiagnostics();
	void refreshCatalogView();

private:
	struct SelectedPreview
	{
		enum class Type { None, Instrument, Preset };
		Type type = Type::None;
		QString displayName;
		QString filePath;
		PresetItemWidget::Kind presetKind = PresetItemWidget::Kind::Xpf;
		Plugin::Descriptor::SubPluginFeatures::Key pluginKey;
		bool canPreview = false;
	};

	void startPreviewHandle(PlayHandle* handle);
	void triggerSelectedPreview();
	void updatePreviewBar();
	void setPreviewButtonPlaying(bool playing);
	void addPlugins();
	void updateRootVisibilities();
	void updateStatusSummary();

	QWidget * m_view;
	QTreeWidget * m_descTree;
	QLabel* m_statusLabel = nullptr;
	QLineEdit* m_searchBar = nullptr;
	QPushButton* m_diagButton = nullptr;
	QToolButton* m_previewToggleBtn = nullptr;
	QLabel* m_previewNameLabel = nullptr;
	QSlider* m_previewVolSlider = nullptr;
	float m_previewVolume = 0.8f;
	SelectedPreview m_selectedPreview;
	PlayHandle* m_previewPlayHandle = nullptr;
	QTimer* m_previewDebounceTimer = nullptr;
	QTimer* m_previewPollTimer = nullptr;
	QElapsedTimer m_previewElapsed;
	QMutex m_previewMutex;
};


class PluginDescWidget : public QWidget
{
	Q_OBJECT
public:
	using PluginKey = Plugin::Descriptor::SubPluginFeatures::Key;
	PluginDescWidget(const PluginKey& _pk, QWidget* _parent, PluginBrowser* _browser = nullptr);
	QString name() const { return m_pluginKey.displayName(); }
	void openInNewInstrumentTrack(QString value);

protected:
	void enterEvent(QEnterEvent* event) override;
	void leaveEvent( QEvent * _e ) override;
	void mousePressEvent( QMouseEvent * _me ) override;
	void mouseMoveEvent( QMouseEvent * _me ) override;
	void mouseReleaseEvent( QMouseEvent * _me ) override;
	void mouseDoubleClickEvent( QMouseEvent * _me ) override;
	void paintEvent( QPaintEvent * _pe ) override;
	void contextMenuEvent(QContextMenuEvent* e) override;

private:
	PluginKey m_pluginKey;
	QPixmap m_logo;
	PluginBrowser* m_browser = nullptr;
	QPoint m_pressPos;
	bool m_mousePressed = false;
	bool m_dragStarted = false;
	bool m_mouseOver;
};


} // namespace mxm::gui

#endif // MXM_GUI_PLUGIN_BROWSER_H
