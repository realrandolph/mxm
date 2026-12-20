/*
 * MxmPluginEditor.cpp - native/floating editor window for bridge plugins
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

#include "MxmPluginEditor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

#include <QCloseEvent>
#include <QMetaObject>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTimer>
#include <QVBoxLayout>

#if defined(MXM_HAVE_PLUGIN_EDITOR_X11) || defined(MXM_HAVE_LV2_UI)
#include <QGuiApplication>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#endif

namespace mxm
{
namespace gui
{

namespace native
{
void configureWindow(QWidget* window)
{
	window->setAttribute(Qt::WA_NativeWindow, true);
	window->setAttribute(Qt::WA_DontCreateNativeAncestors, true);
	window->setAttribute(Qt::WA_DeleteOnClose, false);
}

void showWindow(QWidget* window, QWidget* host)
{
	host->createWinId();
	window->show();
	window->raise();
}
} // namespace native

namespace
{
void applyEditorSize(QWidget* editor, bool resizable, const QSize& size)
{
	if (resizable) { editor->resize(size); }
	else { editor->setFixedSize(size); }
}
} // namespace

#if defined(MXM_HAVE_PLUGIN_EDITOR_X11) || defined(MXM_HAVE_LV2_UI)
namespace
{
Display* x11Display()
{
	auto* x11 = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
	return x11 ? x11->display() : nullptr;
}

template<typename Function>
void forEachChild(Display* display, WId parent, Function&& function)
{
	Window rootRet = 0, parentRet = 0;
	Window* children = nullptr;
	unsigned int count = 0;
	if (!XQueryTree(display, parent, &rootRet, &parentRet, &children, &count)) { return; }
	for (unsigned int i = 0; i < count; ++i)
	{
		if (!function(children[i])) { break; }
	}
	if (children) { XFree(children); }
}

QSize queryWindowSize(Display* display, WId window)
{
	if (!display || !window) { return {}; }
	Window rootRet = 0;
	int x = 0, y = 0;
	unsigned int width = 0, height = 0, border = 0, depth = 0;
	if (!XGetGeometry(display, window, &rootRet, &x, &y, &width, &height, &border, &depth)
		|| width == 0 || height == 0)
	{
		return {};
	}
	return {static_cast<int>(width), static_cast<int>(height)};
}

// The plugin creates its editor window as a child of the mapped native host
// window (kPlatformTypeX11EmbedWindowID), exactly like the Suil/LV2 host. We
// find it as the largest direct child of the host rather than reparenting it
// into a QX11EmbedContainer, which corrupts the plugin's window lifecycle.
WId largestChildWindow(WId parent)
{
	Display* display = x11Display();
	if (!display || !parent) { return 0; }
	WId best = 0;
	qint64 bestArea = 0;
	forEachChild(display, parent, [&](WId child)
	{
		const QSize size = queryWindowSize(display, child);
		const qint64 area = static_cast<qint64>(size.width()) * size.height();
		if (area > bestArea) { bestArea = area; best = child; }
		return true;
	});
	return best;
}

// A plugin-managed child window is not necessarily mapped by the plugin; map it
// explicitly, as the LV2 host does with the widget Suil returns.
void mapIfUnmapped(WId window)
{
	Display* display = x11Display();
	if (!display || !window) { return; }
	XWindowAttributes attributes{};
	if (XGetWindowAttributes(display, window, &attributes)
		&& attributes.map_state == IsUnmapped)
	{
		XMapWindow(display, window);
		XFlush(display);
	}
}

// Resize the editor window to the plugin's actual window geometry. Some plugins
// report a stale/default size via IPlugView::getSize() (u-he reports 1200x600
// while its real UI is 1550x930), so the plugin window is authoritative.
QSize mapAndQueryEditorLogicalSize(QWidget* editor, QWidget* host)
{
	const WId child = largestChildWindow(host->winId());
	if (!child) { return {}; }
	mapIfUnmapped(child);
	const QSize physical = queryWindowSize(x11Display(), child);
	return physical.isEmpty() ? QSize{} : native::physicalToLogicalSize(editor, physical);
}

void resizeEditorWindow(QWidget* host)
{
	if (const WId child = largestChildWindow(host->winId()))
	{
		const QSize physical = native::logicalToPhysicalSize(host, host->size());
		native::resizeWindow(child, physical.width(), physical.height());
		native::flush();
	}
}

bool windowBelongsToCurrentProcess(Display* display, WId window)
{
	const Atom pidAtom = XInternAtom(display, "_NET_WM_PID", True);
	if (pidAtom == None) { return true; }
	Atom actualType = None;
	int actualFormat = 0;
	unsigned long nItems = 0;
	unsigned long bytesAfter = 0;
	unsigned char* data = nullptr;
	if (XGetWindowProperty(display, window, pidAtom, 0, 1, False, XA_CARDINAL,
		&actualType, &actualFormat, &nItems, &bytesAfter, &data) != Success)
	{
		return false;
	}
	bool matches = false;
	if (data)
	{
		if (actualFormat == 32 && nItems >= 1)
		{
			const auto pid = static_cast<pid_t>(*reinterpret_cast<unsigned long*>(data));
			matches = (pid == getpid());
		}
		XFree(data);
	}
	return matches;
}

// Enumerate the direct children of the root window (i.e. top-level windows).
std::vector<WId> topLevelWindows()
{
	std::vector<WId> result;
	if (Display* display = x11Display())
	{
		forEachChild(display, DefaultRootWindow(display),
			[&](WId child) { result.push_back(child); return true; });
	}
	return result;
}

// Reparents a newly created top-level plugin window into the host, skipping
// windows that existed before attach or are window-manager frames for them.
bool embedNewTopLevelWindow(WId host, const std::vector<WId>& known)
{
	Display* display = x11Display();
	if (!display || !host) { return false; }
	// A conforming plugin has already embedded its editor directly. Stop the
	// top-level fallback before a plugin-owned popup appears and is mistaken for
	// an editor that needs reparenting.
	if (largestChildWindow(host)) { return true; }
	for (const WId window : topLevelWindows())
	{
		if (std::find(known.begin(), known.end(), window) != known.end()) { continue; }
		XWindowAttributes attrs{};
		if (!XGetWindowAttributes(display, window, &attrs)
			|| attrs.c_class != InputOutput
			|| attrs.override_redirect
			|| attrs.map_state == IsUnmapped)
		{
			continue;
		}
		if (!windowBelongsToCurrentProcess(display, window)) { continue; }
		bool isFrame = false;
		forEachChild(display, window, [&](WId child)
		{
			isFrame = std::find(known.begin(), known.end(), child) != known.end();
			return !isFrame;
		});
		if (isFrame) { continue; }
		XReparentWindow(display, window, host, 0, 0);
		XMapRaised(display, window);
		XFlush(display);
		return true;
	}
	return false;
}
} // namespace

namespace native
{
bool isAvailable()
{
	return x11Display() != nullptr;
}

void mapWindow(WId window, bool sync)
{
	if (Display* display = x11Display(); display && window)
	{
		XMapRaised(display, window);
		if (sync) { XSync(display, False); }
	}
}

QSize windowSize(WId window)
{
	return queryWindowSize(x11Display(), window);
}

void resizeWindow(WId window, int width, int height)
{
	if (Display* display = x11Display(); display && window)
	{
		XResizeWindow(display, window, static_cast<unsigned int>(width),
			static_cast<unsigned int>(height));
	}
}

QSize physicalToLogicalSize(const QWidget* widget, const QSize& physical)
{
	const qreal dpr = widget ? std::max<qreal>(1.0, widget->devicePixelRatioF()) : 1.0;
	if (dpr <= 1.001) { return physical; }
	return {std::max(1, static_cast<int>(std::lround(physical.width() / dpr))),
		std::max(1, static_cast<int>(std::lround(physical.height() / dpr)))};
}

QSize logicalToPhysicalSize(const QWidget* widget, const QSize& logical)
{
	const qreal dpr = widget ? std::max<qreal>(1.0, widget->devicePixelRatioF()) : 1.0;
	if (dpr <= 1.001) { return logical; }
	return {std::max(1, static_cast<int>(std::lround(logical.width() * dpr))),
		std::max(1, static_cast<int>(std::lround(logical.height() * dpr)))};
}

void flush()
{
	if (Display* display = x11Display()) { XFlush(display); }
}
} // namespace native
#endif // MXM_HAVE_PLUGIN_EDITOR_X11 || MXM_HAVE_LV2_UI

MxmPluginEditor::MxmPluginEditor(bridge::IPlugin* plugin, QWidget* parent)
	: QWidget(parent, Qt::Window)
	, m_plugin(plugin)
{
	native::configureWindow(this);
	auto* layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);

	// Plain native child window that we give to the plugin as its parent. This
	// mirrors the LV2 native-UI host (Lv2UiHost): QX11EmbedContainer must not be
	// used because it interferes with the plugin's window lifecycle.
	m_editorHost = new QWidget(this);
	native::configureWindow(m_editorHost);
	layout->addWidget(m_editorHost);

	if (m_plugin)
	{
		setWindowTitle(m_plugin->name());
		m_plugin->setEditorResizeCallback([this](int32_t width, int32_t height)
		{
			if (width <= 0 || height <= 0) { return; }
			// resizeView may be invoked from the plugin's own UI thread; marshal
			// the resize back onto the Qt GUI thread so we never touch a QWidget
			// from a foreign thread.
			QMetaObject::invokeMethod(this, [this, width, height]()
			{
				applyPluginSize({width, height});
			}, Qt::QueuedConnection);
		});
	}

	m_syncTimer = new QTimer(this);
	m_syncTimer->setInterval(30);
	connect(m_syncTimer, &QTimer::timeout, this, [this]()
	{
		if (m_idleSyncCallback) { m_idleSyncCallback(); }
	});

#ifdef MXM_HAVE_PLUGIN_EDITOR_X11
	m_x11Timer = new QTimer(this);
	m_x11Timer->setInterval(50);
	connect(m_x11Timer, &QTimer::timeout, this, [this]()
	{
		if (!m_attached) { m_x11Timer->stop(); return; }
		++m_x11Tick;
		if (!m_embedDone && m_x11Tick <= 60)
			m_embedDone = embedNewTopLevelWindow(m_editorHost->winId(), m_embedBefore);
		if (m_x11Tick % 2 == 0)
		{
			const QSize logical = mapAndQueryEditorLogicalSize(this, m_editorHost);
			if (!logical.isEmpty() && logical != size()) { applyPluginSize(logical); }
		}
		if (m_x11Tick >= 100) { m_x11Timer->stop(); }
	});
#endif // MXM_HAVE_PLUGIN_EDITOR_X11
}

void MxmPluginEditor::setIdleSyncCallback(std::function<void()> callback)
{
	m_idleSyncCallback = std::move(callback);
	if (m_syncTimer)
	{
		if (m_idleSyncCallback && isVisible()) { m_syncTimer->start(); }
		else if (!m_idleSyncCallback) { m_syncTimer->stop(); }
	}
}

MxmPluginEditor::~MxmPluginEditor()
{
	// Clear the resize callback first so the plugin can never invoke a
	// callback on a half-destroyed editor.
	if (m_plugin)
	{
		m_plugin->setEditorResizeCallback(nullptr);
	}
	detach();
}

void MxmPluginEditor::applyPluginSize(const QSize& logicalSize)
{
	if (m_resizingFromPlugin || !logicalSize.isValid() || logicalSize.isEmpty()) { return; }
	m_resizingFromPlugin = true;
	applyEditorSize(this, m_plugin && m_plugin->editorIsResizable(), logicalSize);
	m_resizingFromPlugin = false;
}

void MxmPluginEditor::open()
{
	if (m_detachPending) { detach(); }

	// Show (and therefore map) the window and its native host before attaching
	// the plugin, then map the host and flush, exactly like the LV2 UI host.
	native::showWindow(this, m_editorHost);

#ifdef MXM_HAVE_PLUGIN_EDITOR_X11
	const std::vector<WId> before = topLevelWindows();
	native::mapWindow(m_editorHost->winId(), true);
#endif

	attach();
	if (!m_attached)
	{
		hide();
		return;
	}
	raise();
	activateWindow();

#ifdef MXM_HAVE_PLUGIN_EDITOR_X11
	// Map the plugin's child window and match the editor to its real size.
	const QSize logical = mapAndQueryEditorLogicalSize(this, m_editorHost);
	if (!logical.isEmpty() && logical != size()) { applyPluginSize(logical); }

	// Some plugins create their editor as a top-level window instead of a child
	// of the host. Reparent any such window into the host, retrying briefly for
	// plugins that create their window asynchronously, and poll for asynchronous
	// resizes.
	m_embedBefore = before;
	m_embedDone = embedNewTopLevelWindow(m_editorHost->winId(), m_embedBefore);
	m_x11Tick = 0;
	m_x11Timer->start();
#endif // MXM_HAVE_PLUGIN_EDITOR_X11
}

void MxmPluginEditor::attach()
{
	if (m_attached || !m_plugin) { return; }

	WId windowId = m_editorHost->winId();
	if (!windowId)
	{
		m_editorHost->createWinId();
		windowId = m_editorHost->winId();
	}

	if (!m_plugin->openEditor(reinterpret_cast<void*>(static_cast<uintptr_t>(windowId))))
	{
		return;
	}
	m_attached = true;

	QSize size = m_plugin->editorSize();
#ifdef MXM_HAVE_PLUGIN_EDITOR_X11
	// Prefer the plugin's actual window geometry when it is larger than the size
	// it reports via IPlugView::getSize().
	const QSize childSize = native::physicalToLogicalSize(
		this, native::windowSize(largestChildWindow(m_editorHost->winId())));
	if (childSize.isValid()
		&& static_cast<qint64>(childSize.width()) * childSize.height()
		> static_cast<qint64>(size.width()) * size.height())
	{
		size = childSize;
	}
#endif

	if (size.width() > 0 && size.height() > 0)
	{
		applyPluginSize(size);
	}
}

void MxmPluginEditor::detach()
{
	if (m_x11Timer) { m_x11Timer->stop(); }
	const bool needClose = (m_attached || m_detachPending) && m_plugin;
	m_attached = false;
	m_detachPending = false;
	if (needClose) { m_plugin->closeEditor(); }
}

void MxmPluginEditor::showEvent(QShowEvent* event)
{
	QWidget::showEvent(event);
	if (m_syncTimer && m_idleSyncCallback) { m_syncTimer->start(); }
#ifdef MXM_HAVE_PLUGIN_EDITOR_X11
	if (const WId child = largestChildWindow(m_editorHost->winId()))
	{
		mapIfUnmapped(child);
	}
#endif
}

void MxmPluginEditor::closeEvent(QCloseEvent* event)
{
	if (m_syncTimer) { m_syncTimer->stop(); }
	if (m_x11Timer) { m_x11Timer->stop(); }
	event->accept();
	hide();
	emit closed();

	// Defer the actual detach (which destroys the plugin's editor view) to the
	// next event loop iteration, mirroring the LV2 native-UI host. Tearing the
	// view down synchronously inside the close event can re-enter the plugin
	// while it is still handling the close and cause lifecycle crashes.
	if (m_attached && m_plugin)
	{
		m_attached = false;
		m_detachPending = true;
		QTimer::singleShot(0, this, [this]()
		{
			if (m_detachPending) { detach(); }
		});
	}
}

void MxmPluginEditor::resizeEvent(QResizeEvent* event)
{
	QWidget::resizeEvent(event);
	if (!m_attached || !m_plugin || m_resizingFromPlugin)
	{
		return;
	}

#ifdef MXM_HAVE_PLUGIN_EDITOR_X11
	// Keep the plugin's child window matched to the host.
	resizeEditorWindow(m_editorHost);
#endif

	if (!m_plugin->editorIsResizable())
	{
		return;
	}

	// Ask the plugin to constrain the requested size and notify it of the final
	// size via onSize() so resizable UIs (e.g. Surge) reflow correctly.
	const QSize accepted = m_plugin->resizeEditor(m_editorHost->size());
	if (accepted.isValid() && accepted != m_editorHost->size())
	{
		m_resizingFromPlugin = true;
		resize(accepted);
		m_resizingFromPlugin = false;
	}
}

} // namespace gui
} // namespace mxm
