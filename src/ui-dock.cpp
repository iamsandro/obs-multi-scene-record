#include "ui-dock.hpp"
#include "ui-slot-editor.hpp"
#include "manager.hpp"

#include <obs.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <graphics/graphics.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#if !defined(_WIN32) && !defined(__APPLE__)
#include <obs-nix-platform.h>
#endif

#include <QAction>
#include <QCloseEvent>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QListWidget>
#include <QSettings>
#include <QSpinBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QToolButton>
#include <QGridLayout>
#include <QPlatformSurfaceEvent>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QWheelEvent>
#include <QWindow>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace {

const std::vector<SlotSize> kBuiltinSizes = {{1920, 1080}, {810, 1080}, {720, 960}, {540, 960}};

const QColor kRed(232, 72, 72);
const QColor kAmber(230, 160, 50);

enum class Glyph {
	Record,
	Stop,
	Pause,
	Resume,
	Horizontal,
	Vertical,
	Settings,
	Multiview,
	Interact,
	Headphones,
	Expand,
	Collapse,
	Properties
};

// Painted rather than taken from a font or theme, so the icons look the same
// with every OBS theme and system font.
QIcon glyph(Glyph g, const QColor &color)
{
	QPixmap pm(48, 48);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	switch (g) {
	case Glyph::Record:
		p.drawEllipse(9, 9, 30, 30);
		break;
	case Glyph::Stop:
		p.drawRoundedRect(11, 11, 26, 26, 3, 3);
		break;
	case Glyph::Pause:
		p.drawRoundedRect(12, 10, 9, 28, 2, 2);
		p.drawRoundedRect(27, 10, 9, 28, 2, 2);
		break;
	case Glyph::Resume: {
		const QPoint tri[] = {{14, 9}, {39, 24}, {14, 39}};
		p.drawPolygon(tri, 3);
		break;
	}
	case Glyph::Expand:     // corners pointing out
	case Glyph::Collapse: { // corners pointing in
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(color, 4));
		for (const int x : {8, 40})
			for (const int y : {8, 40}) {
				const int dx = x < 24 ? 1 : -1, dy = y < 24 ? 1 : -1;
				if (g == Glyph::Expand) {
					p.drawLine(x, y, x + 10 * dx, y);
					p.drawLine(x, y, x, y + 10 * dy);
				} else {
					p.drawLine(x, y + 10 * dy, x + 10 * dx, y + 10 * dy);
					p.drawLine(x + 10 * dx, y, x + 10 * dx, y + 10 * dy);
				}
			}
		break;
	}
	case Glyph::Properties: // gear
		p.translate(24, 24);
		for (int i = 0; i < 8; ++i) {
			p.drawRoundedRect(-4, -20, 8, 10, 2, 2);
			p.rotate(45);
		}
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(color, 7));
		p.drawEllipse(QPoint(0, 0), 11, 11);
		break;
	case Glyph::Headphones:
		p.drawRoundedRect(6, 25, 9, 16, 3, 3);
		p.drawRoundedRect(33, 25, 9, 16, 3, 3);
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(color, 4));
		p.drawArc(9, 8, 30, 36, 0, 180 * 16);
		break;
	case Glyph::Interact: { // mouse pointer
		const QPoint arrow[] = {{14, 6}, {14, 37}, {21, 31}, {26, 42}, {32, 39}, {27, 29}, {37, 28}};
		p.drawPolygon(arrow, 7);
		break;
	}
	case Glyph::Multiview: // four tiles
		for (int i = 0; i < 4; ++i)
			p.drawRoundedRect(i % 2 ? 26 : 6, i / 2 ? 26 : 8, 16, 14, 2, 2);
		break;
	case Glyph::Settings: // sliders
		for (int i = 0; i < 3; ++i) {
			const int y = 12 + i * 12, knob = i == 1 ? 30 : 16;
			p.drawRect(6, y - 1, 36, 3);
			p.drawEllipse(knob - 5, y - 5, 11, 11);
		}
		break;
	case Glyph::Horizontal:
	case Glyph::Vertical:
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(color, 4));
		if (g == Glyph::Horizontal)
			p.drawRoundedRect(5, 13, 38, 22, 3, 3);
		else
			p.drawRoundedRect(13, 5, 22, 38, 3, 3);
		break;
	}
	return QIcon(pm);
}

QToolButton *icon_button(const QString &tip)
{
	auto *b = new QToolButton;
	b->setFixedSize(28, 28);
	b->setIconSize(QSize(18, 18));
	b->setToolTip(tip);
	b->setAccessibleName(tip);
	return b;
}

QString size_text(uint32_t w, uint32_t h)
{
	return QString("%1x%2").arg(w).arg(h);
}

// "WxH" back to a size; empty on anything the encoder could not take.
SlotSize parse_size(const QString &text)
{
	const QStringList p = text.split('x');
	if (p.size() != 2)
		return {};
	const SlotSize s{p[0].toUInt(), p[1].toUInt()};
	const bool ok = s.w >= 64 && s.w <= 7680 && s.h >= 64 && s.h <= 4320 && s.w % 2 == 0 && s.h % 2 == 0;
	return ok ? s : SlotSize{};
}

// The preferred size if it is listed with that orientation, else the first one.
SlotSize pick_default(const std::vector<SlotSize> &sizes, const SlotSize &want, bool horizontal)
{
	SlotSize first;
	for (const auto &s : sizes) {
		if (s.horizontal() != horizontal)
			continue;
		if (s == want)
			return s;
		if (!first.w)
			first = s;
	}
	return first;
}

QString time_text(uint64_t ms)
{
	const uint64_t s = ms / 1000;
	const QString mm_ss = QString("%1:%2").arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
	return s >= 3600 ? QString("%1:%2").arg(s / 3600).arg(mm_ss) : mm_ss;
}

QString tracks_text(uint32_t mask)
{
	QStringList on;
	for (int i = 0; i < 6; ++i)
		if (mask & (1u << i))
			on << QString::number(i + 1);
	return on.isEmpty() ? QString() : (on.size() == 1 ? "Pista " : "Pistas ") + on.join(", ");
}

std::shared_ptr<SceneSlot> find_slot(const std::string &id)
{
	for (auto &s : SlotManager::instance().snapshot_slots().items)
		if (s->config().id == id)
			return s;
	return nullptr;
}

// Size actually recorded: a slot that borrows an encoder uses its owner's.
SceneSlot::Config video_config(const SceneSlot::Config &c)
{
	SceneSlot::Config owner;
	if (!c.shared_encoder_slot_id.empty() &&
	    SlotManager::instance().config_by_slot_id(c.shared_encoder_slot_id, owner))
		return owner;
	return c;
}

// Visible sources of the slot's scene that accept interaction. Just the linked
// one when it is among them, since that is the slot's main source.
std::vector<size_link::SourceItem> interactive_sources(const SceneSlot::Config &c)
{
	std::vector<size_link::SourceItem> out;
	for (auto &s : size_link::list_sources(c.scene_name)) {
		if (!s.interactive || !s.visible)
			continue;
		if (s.uuid == c.size_source_uuid)
			return {s};
		out.push_back(std::move(s));
	}
	return out;
}

// The scene being edited: preview in studio mode, otherwise the live one.
obs_source_t *edited_scene()
{
	obs_source_t *s = obs_frontend_get_current_preview_scene();
	return s ? s : obs_frontend_get_current_scene();
}

} // namespace

// =============================================================================
// settings
// =============================================================================

DockSettings DockSettings::load()
{
	QSettings q("OBS Studio", "multi-scene-record");
	DockSettings d;
	d.allow_pause = q.value("dock/allow_pause", false).toBool();
	d.keep_audio = q.value("dock/keep_audio", false).toBool();
	for (const QString &t : q.value("dock/sizes").toStringList()) {
		const SlotSize s = parse_size(t);
		if (s.w && std::find(d.sizes.begin(), d.sizes.end(), s) == d.sizes.end())
			d.sizes.push_back(s);
	}
	if (d.sizes.empty())
		d.sizes = kBuiltinSizes;
	for (const bool horizontal : {true, false})
		if (!pick_default(d.sizes, {}, horizontal).w)
			d.sizes.push_back(horizontal ? SlotSize{1920, 1080} : SlotSize{810, 1080});
	d.default_horizontal =
		pick_default(d.sizes, parse_size(q.value("dock/default_horizontal", "1920x1080").toString()), true);
	d.default_vertical =
		pick_default(d.sizes, parse_size(q.value("dock/default_vertical", "810x1080").toString()), false);
	return d;
}

void DockSettings::save() const
{
	QSettings q("OBS Studio", "multi-scene-record");
	QStringList list;
	for (const auto &s : sizes)
		list << size_text(s.w, s.h);
	q.setValue("dock/allow_pause", allow_pause);
	q.setValue("dock/keep_audio", keep_audio);
	q.setValue("dock/sizes", list);
	q.setValue("dock/default_horizontal", size_text(default_horizontal.w, default_horizontal.h));
	q.setValue("dock/default_vertical", size_text(default_vertical.w, default_vertical.h));
}

namespace {

// Scenes of the slots that share an encoder, one line per group.
QStringList shared_encoder_groups()
{
	QStringList out;
	const auto items = SlotManager::instance().snapshot_slots().items;
	for (auto &owner : items) {
		QStringList names;
		for (auto &s : items)
			if (s->config().shared_encoder_slot_id == owner->config().id)
				names << QString::fromStdString(s->config().scene_name);
		if (!names.isEmpty())
			out << QString::fromStdString(owner->config().scene_name) + ", " + names.join(", ");
	}
	return out;
}

bool edit_settings(QWidget *parent, DockSettings &settings)
{
	DockSettings d = settings;
	QDialog dlg(parent);
	dlg.setWindowTitle("Ajustes de Multi-Scene Record");

	auto *pause = new QCheckBox(QString::fromUtf8("Mostrar el botón de pausa en cada slot"));
	pause->setObjectName("msrAllowPause");
	pause->setChecked(d.allow_pause);
	auto *pause_note = new QLabel(QString::fromUtf8(
		"Para pausar un slot sin afectar a otro, cada uno debe tener su propio encoder de video."));
	pause_note->setWordWrap(true);
	pause_note->setStyleSheet("color:rgb(150,150,150);");
	auto *pause_box = new QGroupBox("Pausa");
	auto *pause_lay = new QVBoxLayout(pause_box);
	pause_lay->addWidget(pause);
	pause_lay->addWidget(pause_note);

	QObject::connect(pause, &QCheckBox::toggled, &dlg, [&dlg](bool on) {
		if (!on)
			return;
		QString msg = QString::fromUtf8("La pausa funciona si cada slot tiene su propio encoder de video.\n\n"
						"Si dos slots comparten encoder y los dos están grabando, el plugin "
						"no te va a dejar pausarlos.");
		const QStringList groups = shared_encoder_groups();
		msg += groups.isEmpty()
			       ? QString::fromUtf8("\n\nAhora ningún slot comparte encoder: podés usarla en todos.")
			       : QString::fromUtf8("\n\nEstas escenas comparten encoder ahora:\n%1\n\nPara cambiarlo: "
						   "menú de la fila, Configurar, Video encoder.")
					 .arg(groups.join("\n"));
		QMessageBox::information(&dlg, "Pausa activada", msg);
	});

	auto *audio = new QCheckBox(QString::fromUtf8("Mantener activo el audio de todas las escenas con slot"));
	audio->setObjectName("msrKeepAudio");
	audio->setChecked(d.keep_audio);
	auto *audio_note = new QLabel(QString::fromUtf8(
		"OBS silencia las escenas que no están al aire. Con esto se graban con sonido aunque estés viendo otra. "
		"Cada fuente debe tener su propia pista."));
	audio_note->setWordWrap(true);
	audio_note->setStyleSheet("color:rgb(150,150,150);");
	auto *audio_box = new QGroupBox("Audio");
	auto *audio_lay = new QVBoxLayout(audio_box);
	audio_lay->addWidget(audio);
	audio_lay->addWidget(audio_note);

	QObject::connect(audio, &QCheckBox::toggled, &dlg, [&dlg](bool on) {
		if (!on)
			return;
		QString msg =
			QString::fromUtf8("El audio de todas las escenas con slot va a sonar a la vez en la mezcla "
					  "de OBS. Si transmitís o usás la grabación normal de OBS, también "
					  "entra ahí.\n\n");
		const auto leaks = keep_audio::find_leaks();
		if (leaks.empty()) {
			msg += QString::fromUtf8(
				"Las pistas están bien separadas: ninguna escena se va a oír en el video "
				"de otra.");
		} else {
			msg += QString::fromUtf8("Atención: estas fuentes se van a oír en videos de otras escenas:\n");
			for (size_t i = 0; i < leaks.size() && i < 8; ++i) {
				QStringList scenes;
				for (const auto &n : leaks[i].scenes)
					scenes << QString::fromStdString(n);
				msg += QString::fromUtf8("\n• %1: %2")
					       .arg(QString::fromStdString(leaks[i].source), scenes.join(", "));
			}
			msg += QString::fromUtf8("\n\nPara separarlas: en OBS, Editar, Propiedades avanzadas de audio, "
						 "dejá marcada en cada fuente solo la pista de su slot.");
		}
		QMessageBox::information(&dlg, "Audio de todas las escenas", msg);
	});

	auto *list = new QListWidget;
	list->setObjectName("msrSizes");
	list->setMinimumHeight(120);
	auto *w = new QSpinBox;
	auto *h = new QSpinBox;
	w->setObjectName("msrWidth");
	h->setObjectName("msrHeight");
	w->setRange(64, 7680);
	h->setRange(64, 4320);
	w->setSingleStep(2);
	h->setSingleStep(2);
	w->setValue(1280);
	h->setValue(720);
	auto *add = new QPushButton("Agregar medida");
	auto *remove = new QPushButton("Quitar seleccionada");
	auto *error = new QLabel;
	error->setObjectName("msrError");
	error->setWordWrap(true);
	error->setStyleSheet("color:" + kRed.name() + ";");
	auto *def_h = new QComboBox;
	auto *def_v = new QComboBox;
	def_h->setObjectName("msrDefaultH");
	def_v->setObjectName("msrDefaultV");

	auto *add_row = new QHBoxLayout;
	add_row->addWidget(new QLabel("Ancho"));
	add_row->addWidget(w, 1);
	add_row->addWidget(new QLabel("Alto"));
	add_row->addWidget(h, 1);
	add_row->addWidget(add);
	auto *defaults = new QFormLayout;
	defaults->addRow(QString::fromUtf8("El ícono horizontal usa"), def_h);
	defaults->addRow(QString::fromUtf8("El ícono vertical usa"), def_v);
	auto *size_box = new QGroupBox(QString::fromUtf8("Medidas de grabación"));
	auto *size_lay = new QVBoxLayout(size_box);
	size_lay->addWidget(list);
	size_lay->addWidget(remove, 0, Qt::AlignLeft);
	size_lay->addLayout(add_row);
	size_lay->addWidget(error);
	size_lay->addLayout(defaults);

	auto repaint = [&]() {
		d.default_horizontal = pick_default(d.sizes, d.default_horizontal, true);
		d.default_vertical = pick_default(d.sizes, d.default_vertical, false);
		const int row = list->currentRow();
		list->clear();
		def_h->clear();
		def_v->clear();
		for (const auto &s : d.sizes) {
			const QString t = size_text(s.w, s.h);
			list->addItem(QString(s.horizontal() ? "Horizontal  " : "Vertical  ") + t);
			(s.horizontal() ? def_h : def_v)->addItem(t);
		}
		def_h->setCurrentText(size_text(d.default_horizontal.w, d.default_horizontal.h));
		def_v->setCurrentText(size_text(d.default_vertical.w, d.default_vertical.h));
		list->setCurrentRow(std::min(row, list->count() - 1));
	};
	repaint();

	QObject::connect(def_h, QOverload<int>::of(&QComboBox::activated), &dlg,
			 [&](int) { d.default_horizontal = parse_size(def_h->currentText()); });
	QObject::connect(def_v, QOverload<int>::of(&QComboBox::activated), &dlg,
			 [&](int) { d.default_vertical = parse_size(def_v->currentText()); });
	QObject::connect(add, &QPushButton::clicked, &dlg, [&]() {
		// Video encoding needs even dimensions.
		const SlotSize s{(uint32_t)w->value() & ~1u, (uint32_t)h->value() & ~1u};
		if (std::find(d.sizes.begin(), d.sizes.end(), s) != d.sizes.end()) {
			error->setText(QString::fromUtf8("La medida %1 ya está en la lista.").arg(size_text(s.w, s.h)));
			return;
		}
		error->clear();
		d.sizes.push_back(s);
		repaint();
		list->setCurrentRow(list->count() - 1);
	});
	QObject::connect(remove, &QPushButton::clicked, &dlg, [&]() {
		const int row = list->currentRow();
		if (row < 0) {
			error->setText(QString::fromUtf8("Elegí primero una medida de la lista."));
			return;
		}
		const bool horizontal = d.sizes[(size_t)row].horizontal();
		if (std::count_if(d.sizes.begin(), d.sizes.end(),
				  [&](const SlotSize &s) { return s.horizontal() == horizontal; }) < 2) {
			error->setText(QString::fromUtf8("Tiene que quedar al menos una medida %1.")
					       .arg(horizontal ? "horizontal" : "vertical"));
			return;
		}
		error->clear();
		d.sizes.erase(d.sizes.begin() + row);
		repaint();
	});

	auto *buttons = new QDialogButtonBox;
	QObject::connect(buttons->addButton("Guardar", QDialogButtonBox::AcceptRole), &QPushButton::clicked, &dlg,
			 &QDialog::accept);
	QObject::connect(buttons->addButton("Cancelar", QDialogButtonBox::RejectRole), &QPushButton::clicked, &dlg,
			 &QDialog::reject);

	auto *lay = new QVBoxLayout(&dlg);
	lay->addWidget(audio_box);
	lay->addWidget(pause_box);
	lay->addWidget(size_box);
	lay->addWidget(buttons);
	if (dlg.exec() != QDialog::Accepted)
		return false;
	d.allow_pause = pause->isChecked();
	d.keep_audio = audio->isChecked();
	settings = d;
	return true;
}

} // namespace

// =============================================================================
// SlotRow
// =============================================================================

SlotRow::SlotRow(QWidget *parent) : QFrame(parent)
{
	setObjectName("msrSlotRow");
	setAttribute(Qt::WA_StyledBackground, true);

	rec_btn = icon_button("Grabar");
	pause_btn = icon_button("Pausar");

	title = new QLabel;
	subtitle = new QLabel;
	for (QLabel *l : {title, subtitle}) {
		l->setTextFormat(Qt::PlainText);
		l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
		l->setMinimumWidth(60);
		l->setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	QFont bold = title->font();
	bold.setBold(true);
	title->setFont(bold);
	auto *texts = new QVBoxLayout;
	texts->setContentsMargins(4, 0, 4, 0);
	texts->setSpacing(1);
	texts->addWidget(title);
	texts->addWidget(subtitle);

	horizontal_btn = icon_button("Horizontal");
	vertical_btn = icon_button("Vertical");

	size_btn = new QToolButton;
	size_btn->setFixedHeight(28);
	size_btn->setMinimumWidth(92);
	size_btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
	size_btn->setPopupMode(QToolButton::InstantPopup);
	size_btn->setToolTip("Elegir medida");

	interact_btn = icon_button("Interactuar con el navegador");
	interact_btn->setIcon(glyph(Glyph::Interact, palette().color(QPalette::ButtonText)));
	interact_btn->hide();

	more_btn = icon_button(QString::fromUtf8("Más opciones"));
	more_btn->setText(QString::fromUtf8("\xe2\x8b\xaf"));
	more_btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
	more_btn->setPopupMode(QToolButton::InstantPopup);
	more_btn->setStyleSheet("QToolButton::menu-indicator{image:none;width:0px;}");
	auto *menu = new QMenu(more_btn);
	configure_action = menu->addAction("Configurar...");
	replay_action = menu->addAction("Guardar replay");
	enable_action = menu->addAction("Desactivar slot");
	menu->addSeparator();
	remove_action = menu->addAction("Eliminar...");
	more_btn->setMenu(menu);

	auto *lay = new QHBoxLayout(this);
	lay->setContentsMargins(6, 5, 6, 5);
	lay->setSpacing(4);
	lay->addWidget(rec_btn);
	lay->addWidget(pause_btn);
	lay->addLayout(texts, 1);
	lay->addWidget(horizontal_btn);
	lay->addWidget(vertical_btn);
	lay->addWidget(size_btn);
	lay->addWidget(interact_btn);
	lay->addWidget(more_btn);
}

void SlotRow::set_texts(const QString &title_text, const QString &subtitle_text)
{
	if (title_text == title_text_ && subtitle_text == subtitle_text_)
		return;
	title_text_ = title_text;
	subtitle_text_ = subtitle_text;
	elide();
}

void SlotRow::elide()
{
	title->setText(title->fontMetrics().elidedText(title_text_, Qt::ElideRight, title->width()));
	subtitle->setText(subtitle->fontMetrics().elidedText(subtitle_text_, Qt::ElideRight, subtitle->width()));
}

void SlotRow::set_look(bool selected, bool recording, bool paused, bool enabled, bool busy)
{
	const int look = (selected ? 1 : 0) | (recording ? 2 : 0) | (paused ? 4 : 0) | (enabled ? 8 : 0) |
			 (busy ? 16 : 0);
	if (look == look_)
		return;
	look_ = look;
	setStyleSheet(selected ? "#msrSlotRow{background:rgba(70,120,255,50);border:none;"
				 "border-left:3px solid rgb(90,140,255);}"
			       : "#msrSlotRow{background:transparent;border:none;"
				 "border-left:3px solid transparent;}");
	title->setStyleSheet(enabled ? "" : "color:rgb(140,140,140);");
	subtitle->setStyleSheet(QString("color:%1;")
					.arg(paused      ? kAmber.name()
					     : recording ? kRed.name()
							 : QString("rgb(150,150,150)")));
	const QColor fg = palette().color(QPalette::ButtonText);
	rec_btn->setIcon(
		glyph(recording ? Glyph::Stop : Glyph::Record, enabled && !busy ? kRed : QColor(120, 120, 120)));
	rec_btn->setToolTip(!enabled ? "Slot desactivado" : recording ? "Detener" : "Grabar");
	rec_btn->setAccessibleName(rec_btn->toolTip());
	pause_btn->setIcon(glyph(paused ? Glyph::Resume : Glyph::Pause, paused      ? kAmber
									: recording ? fg
										    : QColor(110, 110, 110)));
	pause_btn->setToolTip(paused ? "Reanudar" : "Pausar");
	pause_btn->setAccessibleName(pause_btn->toolTip());
}

void SlotRow::mousePressEvent(QMouseEvent *e)
{
	if (e->button() == Qt::LeftButton)
		emit clicked();
	QFrame::mousePressEvent(e);
}

void SlotRow::mouseDoubleClickEvent(QMouseEvent *e)
{
	if (e->button() == Qt::LeftButton)
		emit double_clicked();
	e->accept();
}

void SlotRow::resizeEvent(QResizeEvent *e)
{
	QFrame::resizeEvent(e);
	layout()->activate();
	elide();
}

// =============================================================================
// multiview
// =============================================================================

ScenePreview::ScenePreview(QWidget *parent) : QWidget(parent)
{
	setAttribute(Qt::WA_PaintOnScreen);
	setAttribute(Qt::WA_StaticContents);
	setAttribute(Qt::WA_NoSystemBackground);
	setAttribute(Qt::WA_OpaquePaintEvent);
	setAttribute(Qt::WA_DontCreateNativeAncestors);
	setAttribute(Qt::WA_NativeWindow);
	setMinimumSize(160, 90);
}

ScenePreview::~ScenePreview()
{
	destroy_display();
	release_scene();
}

QSize ScenePreview::pixel_size() const
{
	return size() * devicePixelRatioF();
}

void ScenePreview::create_display()
{
	if (display_ || !windowHandle() || !windowHandle()->isExposed())
		return;
	const QSize px = pixel_size();
	gs_init_data info = {};
	info.cx = (uint32_t)std::max(px.width(), 1);
	info.cy = (uint32_t)std::max(px.height(), 1);
	info.format = GS_BGRA;
	info.zsformat = GS_ZS_NONE;
#if defined(_WIN32)
	info.window.hwnd = (void *)winId();
#elif defined(__APPLE__)
	info.window.view = (id)winId();
#else
	if (obs_get_nix_platform() != OBS_NIX_PLATFORM_X11_EGL)
		return; // no previews on Wayland; the controls still work
	info.window.id = (uint32_t)winId();
	info.window.display = obs_get_nix_platform_display();
#endif
	display_ = obs_display_create(&info, 0xFF1E1E1E);
	if (display_)
		obs_display_add_draw_callback(display_, &ScenePreview::draw, this);
}

void ScenePreview::destroy_display()
{
	if (!display_)
		return;
	obs_display_remove_draw_callback(display_, &ScenePreview::draw, this);
	obs_display_destroy(display_);
	display_ = nullptr;
}

void ScenePreview::set_rendering(bool on)
{
	if (display_)
		obs_display_set_enabled(display_, on);
}

void ScenePreview::release_scene()
{
	obs_weak_source_t *weak;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		weak = scene_;
		scene_ = nullptr;
	}
	if (!weak)
		return;
	if (obs_source_t *src = obs_weak_source_get_source(weak)) {
		obs_source_dec_showing(src);
		obs_source_release(src);
	}
	obs_weak_source_release(weak);
}

void ScenePreview::set_target(const std::string &scene_name, uint32_t width, uint32_t height)
{
	bool stale;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		width_ = width;
		height_ = height;
		stale = !scene_ || obs_weak_source_expired(scene_);
	}
	if (!stale && scene_name == scene_name_)
		return;
	release_scene();
	scene_name_ = scene_name;
	obs_source_t *src = obs_get_source_by_name(scene_name.c_str());
	if (src && obs_scene_from_source(src)) {
		// Keeps browsers and captures of an off-air scene running.
		obs_source_inc_showing(src);
		std::lock_guard<std::mutex> lk(mtx_);
		scene_ = obs_source_get_weak_source(src);
	}
	obs_source_release(src);
}

void ScenePreview::draw(void *param, uint32_t cx, uint32_t cy)
{
	auto *self = static_cast<ScenePreview *>(param);
	obs_source_t *src = nullptr;
	uint32_t w, h;
	{
		std::lock_guard<std::mutex> lk(self->mtx_);
		if (self->scene_)
			src = obs_weak_source_get_source(self->scene_);
		w = self->width_;
		h = self->height_;
	}
	if (src && w && h && cx && cy) {
		const float scale = std::min((float)cx / (float)w, (float)cy / (float)h);
		const int dw = std::max((int)((float)w * scale), 1);
		const int dh = std::max((int)((float)h * scale), 1);

		gs_viewport_push();
		gs_projection_push();
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_set_viewport(((int)cx - dw) / 2, ((int)cy - dh) / 2, dw, dh);

		// Black frame first: empty areas are recorded as black.
		gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
		vec4 black;
		vec4_set(&black, 0.0f, 0.0f, 0.0f, 1.0f);
		gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &black);
		while (gs_effect_loop(solid, "Solid"))
			gs_draw_sprite(nullptr, 0, w, h);

		obs_source_video_render(src);

		gs_projection_pop();
		gs_viewport_pop();
	}
	obs_source_release(src);
}

bool ScenePreview::event(QEvent *e)
{
	// The native window can go away before the widget does.
	if (e->type() == QEvent::PlatformSurface && static_cast<QPlatformSurfaceEvent *>(e)->surfaceEventType() ==
							    QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
		destroy_display();
	return QWidget::event(e);
}

void ScenePreview::paintEvent(QPaintEvent *)
{
	create_display();
}

void ScenePreview::resizeEvent(QResizeEvent *e)
{
	QWidget::resizeEvent(e);
	create_display();
	const QSize px = pixel_size();
	if (display_)
		obs_display_resize(display_, (uint32_t)std::max(px.width(), 1), (uint32_t)std::max(px.height(), 1));
}

void ScenePreview::mousePressEvent(QMouseEvent *e)
{
	if (e->button() == Qt::LeftButton)
		emit clicked();
}

void ScenePreview::mouseDoubleClickEvent(QMouseEvent *e)
{
	if (e->button() == Qt::LeftButton)
		emit double_clicked();
}

const QColor kGreen(80, 190, 100);
const QColor kSilent(130, 130, 130);

namespace {

// Goes straight to the clicked point, and leaves the wheel alone so that
// scrolling over the window never changes a volume.
class VolumeSlider : public QSlider {
public:
	VolumeSlider() : QSlider(Qt::Horizontal) {}

protected:
	void wheelEvent(QWheelEvent *e) override { e->ignore(); }
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::LeftButton) {
			QStyleOptionSlider opt;
			initStyleOption(&opt);
			const QRect handle =
				style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
			if (!handle.contains(e->pos())) {
				const int span = std::max(width() - handle.width(), 1);
				setValue(QStyle::sliderValueFromPosition(minimum(), maximum(),
									 e->pos().x() - handle.width() / 2, span));
			}
		}
		QSlider::mousePressEvent(e);
	}
};

QPixmap speaker(bool recording_audio)
{
	const QColor color = recording_audio ? kGreen : kSilent;
	QPixmap pm(64, 48);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	const QPoint body[] = {{8, 18}, {16, 18}, {28, 8}, {28, 40}, {16, 30}, {8, 30}};
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawPolygon(body, 6);
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(color, 4));
	if (recording_audio) {
		p.drawArc(24, 16, 16, 16, -60 * 16, 120 * 16);
		p.drawArc(22, 8, 30, 32, -60 * 16, 120 * 16);
	} else {
		p.drawLine(36, 16, 50, 32);
		p.drawLine(50, 16, 36, 32);
	}
	pm.setDevicePixelRatio(2.0);
	return pm;
}

} // namespace

AudioStrip::AudioStrip(QWidget *parent) : QWidget(parent)
{
	setFixedHeight(28);
	fader_ = obs_fader_create(OBS_FADER_LOG);
	icon_ = new QLabel;
	icon_->setFixedSize(32, 24);
	volume_ = new VolumeSlider;
	volume_->setRange(0, 1000);
	volume_->setFixedWidth(120);
	volume_->setAccessibleName("Volumen");
	connect(volume_, &QSlider::valueChanged, this, &AudioStrip::set_volume);
	tracks_label_ = new QLabel;
	tracks_label_->setStyleSheet("color:rgb(170,170,170);");
	listen_btn = icon_button("Escuchar esta escena");
	listen_btn->setFixedSize(28, 24);
	expand_btn = icon_button("");
	expand_btn->setFixedSize(28, 24);
	set_expanded(false);

	auto *lay = new QHBoxLayout(this);
	lay->setContentsMargins(4, 2, 4, 2);
	lay->addWidget(icon_);
	lay->addWidget(volume_);
	lay->addWidget(tracks_label_);
	lay->addStretch();
	lay->addWidget(listen_btn);
	lay->addWidget(expand_btn);
	update_icon();
}

AudioStrip::~AudioStrip()
{
	obs_fader_destroy(fader_);
}

void AudioStrip::set_state(const SceneSlot::Config &cfg, const QString &tracks_text, bool recording, bool listening)
{
	cfg_ = cfg;
	tracks = cfg.audio_tracks;
	recording_ = recording;
	switch (slot_monitor::audio_path(cfg)) {
	case slot_monitor::AudioPath::Ok:
		silence_reason_ = "Ahora hay silencio.";
		break;
	case slot_monitor::AudioPath::NoSource:
		silence_reason_ = QString::fromUtf8("La escena no tiene fuentes con audio visibles.");
		break;
	case slot_monitor::AudioPath::OtherTrack:
		silence_reason_ = QString::fromUtf8("La fuente no envía su audio a la pista de este slot. Revisalo en "
						    "Editar, Propiedades avanzadas de audio.");
		break;
	case slot_monitor::AudioPath::MonitorOnly:
		silence_reason_ = QString::fromUtf8("La fuente está en \"Solo monitorización\": se oye, pero no se "
						    "graba.");
		break;
	case slot_monitor::AudioPath::Muted:
		silence_reason_ = QString::fromUtf8("La fuente está silenciada en el mezclador de OBS.");
		break;
	case slot_monitor::AudioPath::VolumeZero:
		silence_reason_ = QString::fromUtf8("El volumen está en cero.");
		break;
	case slot_monitor::AudioPath::OffAir:
		silence_reason_ = QString::fromUtf8("La escena no está al aire. Activá en Ajustes el audio de todas "
						    "las escenas.");
		break;
	}
	tracks_label_->setText(tracks_text.isEmpty() ? QString("Sin pista") : tracks_text);
	if (listening_ != (int)listening) {
		listening_ = listening;
		listen_btn->setIcon(
			glyph(Glyph::Headphones, listening ? kGreen : palette().color(QPalette::ButtonText)));
		const QString tip = listening ? "Dejar de escuchar" : "Escuchar esta escena";
		listen_btn->setAccessibleName(tip);
		listen_btn->setToolTip(tip + QString::fromUtf8("\nCtrl + clic: sumar o quitar sin cambiar las demás"));
	}
	show_volume();
	update_icon();
}

void AudioStrip::set_expanded(bool expanded)
{
	const QString tip = expanded ? QString::fromUtf8("Volver a la vista múltiple (Esc)")
				     : QString("Ver esta escena en pantalla completa");
	expand_btn->setIcon(glyph(expanded ? Glyph::Collapse : Glyph::Expand, palette().color(QPalette::ButtonText)));
	expand_btn->setToolTip(tip);
	expand_btn->setAccessibleName(tip);
}

void AudioStrip::show_volume()
{
	obs_source_t *src = slot_monitor::main_source(cfg_);
	volume_->setEnabled(src != nullptr);
	if (!src) {
		volume_->setToolTip("Esta escena no tiene fuentes con audio");
		return;
	}
	const float mul = obs_source_get_volume(src);
	if (!volume_->isSliderDown()) {
		obs_fader_set_mul(fader_, mul);
		const QSignalBlocker block(volume_);
		volume_->setValue(qRound(obs_fader_get_deflection(fader_) * 1000.0f));
	}
	const char *name = obs_source_get_name(src);
	QString tip = QString("Volumen de %1: %2")
			      .arg(QString::fromUtf8(name ? name : ""),
				   mul > 0.0f ? QString("%1 dB").arg(20.0 * std::log10((double)mul), 0, 'f', 1)
					      : QString("sin sonido"));
	if (obs_source_muted(src))
		tip += "\nSilenciado en el mezclador de OBS";
	volume_->setToolTip(tip);
	obs_source_release(src);
}

void AudioStrip::set_volume(int position)
{
	if (obs_source_t *src = slot_monitor::main_source(cfg_)) {
		obs_fader_set_deflection(fader_, (float)position / 1000.0f);
		obs_source_set_volume(src, obs_fader_get_mul(fader_));
		obs_source_release(src);
	}
	show_volume();
}

void AudioStrip::update_icon()
{
	const bool audio = tracks && silent_ticks_ < kSilentTicks;
	const QString tip = audio ? QString::fromUtf8(recording_ ? "Se está grabando con audio"
								 : "Hay audio. El slot no está grabando")
				  : QString::fromUtf8(recording_ ? "Se está grabando SIN audio. " : "Sin audio. ") +
					    (tracks ? silence_reason_
						    : QString::fromUtf8("El slot no tiene pistas de audio elegidas."));
	if (tip == icon_->toolTip())
		return;
	icon_->setPixmap(speaker(audio));
	icon_->setToolTip(tip);
}

void AudioStrip::push_peak(float peak)
{
	// Anything but digital silence counts: quiet videos are recorded too.
	silent_ticks_ = peak > 0.00001f ? 0 : std::min(silent_ticks_ + 1, kSilentTicks);
	update_icon();
}

// Setting that names the captured window, for the sources that have one.
static const char *window_setting(obs_source_t *src)
{
	const char *id = obs_source_get_unversioned_id(src);
	if (!id)
		return nullptr;
	if (strcmp(id, "window_capture") == 0)
		return "window";
	if (strcmp(id, "xcomposite_input") == 0)
		return "capture_window";
	if (strcmp(id, "game_capture") == 0) {
		obs_data_t *d = obs_source_get_settings(src);
		const bool window = strcmp(obs_data_get_string(d, "capture_mode"), "window") == 0;
		obs_data_release(d);
		return window ? "window" : nullptr;
	}
	return nullptr;
}

// OBS stores windows as "title:class:program", with ':' and '#' escaped.
static QString window_title(const char *value)
{
	QString title = QString::fromUtf8(value).section(':', 0, 0);
	title.replace("#3A", ":").replace("#22", "#");
	return title.isEmpty() ? QString("Elegir ventana...") : title;
}

SourceBar::SourceBar(QWidget *parent) : QWidget(parent)
{
	constexpr int kMaxFieldWidth = 700;
	setFixedHeight(28);
	url_ = new QLineEdit;
	url_->setPlaceholderText("https://");
	url_->setStyleSheet("padding:0px 8px;"); // the theme's padding cuts the text at this height
	url_->setToolTip(QString::fromUtf8("Dirección del navegador. Enter para abrirla"));
	url_->setAccessibleName(QString::fromUtf8("Dirección del navegador"));
	connect(url_, &QLineEdit::returnPressed, this, &SourceBar::apply_url);
	window_ = new QToolButton;
	window_->setToolButtonStyle(Qt::ToolButtonTextOnly);
	window_->setPopupMode(QToolButton::InstantPopup);
	window_->setToolTip("Ventana capturada. Clic para elegir otra");
	window_->setAccessibleName("Ventana capturada");
	window_->setMenu(new QMenu(window_));
	connect(window_->menu(), &QMenu::aboutToShow, this, &SourceBar::fill_windows);
	name_ = new QLabel;
	name_->setTextFormat(Qt::PlainText);
	name_->setStyleSheet("color:rgb(170,170,170);");
	properties_btn = icon_button("Propiedades de la fuente");
	properties_btn->setFixedSize(28, 24);
	properties_btn->setIcon(glyph(Glyph::Properties, palette().color(QPalette::ButtonText)));

	auto *lay = new QHBoxLayout(this);
	lay->setContentsMargins(4, 2, 4, 2);
	for (QWidget *w : std::initializer_list<QWidget *>{url_, window_, name_}) {
		w->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
		w->setMaximumWidth(kMaxFieldWidth);
		w->setFixedHeight(24);
		w->hide();
		lay->addWidget(w, 1);
	}
	lay->addWidget(properties_btn);
	lay->addStretch();
}

obs_source_t *SourceBar::source() const
{
	return source_name_.empty() ? nullptr : obs_get_source_by_name(source_name_.c_str());
}

void SourceBar::set_slot(const SceneSlot::Config &cfg)
{
	// The linked source, else the first browser, else the first source.
	const size_link::SourceItem *main = nullptr;
	const auto sources = size_link::list_sources(cfg.scene_name, true);
	for (const auto &s : sources) {
		if (!s.visible)
			continue;
		if (s.uuid == cfg.size_source_uuid) {
			main = &s;
			break;
		}
		if (!main || (s.browser && !main->browser))
			main = &s;
	}
	const std::string name = main ? main->name : std::string();
	const bool changed = name != source_name_;
	source_name_ = name;
	properties_btn->setEnabled(main != nullptr);

	obs_source_t *src = source();
	window_key_ = src ? window_setting(src) : nullptr;
	const bool browser = src && main->browser;
	url_->setVisible(browser);
	window_->setVisible(window_key_ != nullptr);
	name_->setVisible(!browser && !window_key_);
	if (!src) {
		name_->setText("Sin fuentes");
		return;
	}
	obs_data_t *d = obs_source_get_settings(src);
	if (browser) {
		const bool local = obs_data_get_bool(d, "is_local_file");
		url_->setReadOnly(local);
		const QString now = QString::fromUtf8(obs_data_get_string(d, local ? "local_file" : "url"));
		// Never overwrite an address that is being typed.
		if ((changed || !url_->hasFocus()) && url_->text() != now) {
			url_->setText(now);
			url_->setCursorPosition(0);
		}
	} else if (window_key_) {
		const QString title = window_title(obs_data_get_string(d, window_key_));
		window_->setText(window_->fontMetrics().elidedText(title, Qt::ElideRight, window_->width() - 24));
	} else {
		name_->setText(QString::fromStdString(name));
	}
	obs_data_release(d);
	obs_source_release(src);
}

void SourceBar::apply_url()
{
	QString url = url_->text().trimmed();
	obs_source_t *src = url.isEmpty() || url_->isReadOnly() ? nullptr : source();
	if (!src)
		return;
	if (!url.contains("://") && !url.startsWith("about:") && !url.startsWith("data:"))
		url.prepend("https://");
	obs_data_t *now = obs_source_get_settings(src);
	const bool same = url == QString::fromUtf8(obs_data_get_string(now, "url"));
	obs_data_release(now);
	if (same) {
		// Same address: reload, through the browser's own button.
		obs_properties_t *props = obs_source_properties(src);
		if (obs_property_t *reload = obs_properties_get(props, "refreshnocache"))
			obs_property_button_clicked(reload, src);
		obs_properties_destroy(props);
	} else {
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "url", url.toUtf8().constData());
		obs_source_update(src, d); // merges: the other settings are kept
		obs_data_release(d);
	}
	obs_source_release(src);
	url_->setText(url);
	url_->clearFocus();
}

void SourceBar::fill_windows()
{
	QMenu *menu = window_->menu();
	menu->clear();
	obs_source_t *src = source();
	if (!src || !window_key_) {
		obs_source_release(src);
		return;
	}
	obs_data_t *d = obs_source_get_settings(src);
	const std::string current = obs_data_get_string(d, window_key_);
	obs_data_release(d);

	const std::string key = window_key_;
	obs_properties_t *props = obs_source_properties(src);
	obs_property_t *list = obs_properties_get(props, window_key_);
	const size_t count = list ? obs_property_list_item_count(list) : 0;
	for (size_t i = 0; i < count; ++i) {
		const char *name = obs_property_list_item_name(list, i);
		const char *value = obs_property_list_item_string(list, i);
		if (!name || !*name || !value || !*value)
			continue;
		QString text = menu->fontMetrics().elidedText(QString::fromUtf8(name), Qt::ElideRight, 600);
		QAction *a = menu->addAction(text.replace("&", "&&"));
		a->setCheckable(true);
		a->setChecked(current == value);
		a->setEnabled(!obs_property_list_item_disabled(list, i));
		connect(a, &QAction::triggered, this, [this, key, v = std::string(value)]() {
			obs_source_t *target = source();
			if (!target)
				return;
			obs_data_t *set = obs_data_create();
			obs_data_set_string(set, key.c_str(), v.c_str());
			obs_source_update(target, set);
			obs_data_release(set);
			obs_source_release(target);
			window_->setText(window_->fontMetrics().elidedText(window_title(v.c_str()), Qt::ElideRight,
									   window_->width() - 24));
		});
	}
	if (menu->isEmpty())
		menu->addAction("No hay ventanas abiertas")->setEnabled(false);
	obs_properties_destroy(props);
	obs_source_release(src);
}

void TrackMeter::on_audio(void *param, size_t track, struct audio_data *data)
{
	auto *self = static_cast<TrackMeter *>(param);
	float peak = 0.0f;
	for (size_t ch = 0; ch < self->planes_; ++ch) {
		const float *s = reinterpret_cast<const float *>(data->data[ch]);
		for (uint32_t i = 0; s && i < data->frames; ++i)
			peak = std::max(peak, std::fabs(s[i]));
	}
	float old = self->peaks_[track].load();
	while (peak > old && !self->peaks_[track].compare_exchange_weak(old, peak)) {
	}
}

void TrackMeter::connect()
{
	audio_t *audio = obs_get_audio();
	if (audio == audio_)
		return;
	audio_ = nullptr; // a previous mixer is gone, and its connections with it
	if (!audio)
		return;
	planes_ = std::min(audio_output_get_channels(audio), (size_t)MAX_AV_PLANES);
	struct audio_convert_info planar = {};
	planar.samples_per_sec = audio_output_get_sample_rate(audio);
	planar.format = AUDIO_FORMAT_FLOAT_PLANAR;
	planar.speakers = audio_output_get_info(audio)->speakers;
	for (size_t i = 0; i < MAX_AUDIO_MIXES; ++i)
		audio_output_connect(audio, i, &planar, &TrackMeter::on_audio, this);
	audio_ = audio;
}

void TrackMeter::disconnect()
{
	if (audio_ && audio_ == obs_get_audio())
		for (size_t i = 0; i < MAX_AUDIO_MIXES; ++i)
			audio_output_disconnect(audio_, i, &TrackMeter::on_audio, this);
	audio_ = nullptr;
}

float TrackMeter::take_peak(size_t track)
{
	return peaks_[track].exchange(0.0f);
}

void MultiviewWindow::update_levels()
{
	meter_.connect();
	float peaks[MAX_AUDIO_MIXES];
	for (size_t i = 0; i < MAX_AUDIO_MIXES; ++i)
		peaks[i] = meter_.take_peak(i);
	for (auto &t : tiles) {
		float peak = 0.0f;
		for (size_t i = 0; i < MAX_AUDIO_MIXES; ++i)
			if (t.audio->tracks & (1u << i))
				peak = std::max(peak, peaks[i]);
		t.audio->push_peak(peak);
	}
}

MultiviewWindow::MultiviewWindow()
{
	setObjectName("msrMultiview");
	setWindowTitle(QString::fromUtf8("Multi-Scene Record - Vista múltiple"));
	setAttribute(Qt::WA_DeleteOnClose);

	start_all_btn = new QPushButton;
	start_all_btn->setIcon(glyph(Glyph::Record, kRed));
	stop_all_btn = new QPushButton;
	stop_all_btn->setIcon(glyph(Glyph::Stop, kRed));
	status = new QLabel;
	full_btn_ = new QPushButton("Pantalla completa");
	connect(full_btn_, &QPushButton::clicked, this, &MultiviewWindow::toggle_full_screen);
	connect(new QShortcut(QKeySequence(Qt::Key_F11), this), &QShortcut::activated, this,
		&MultiviewWindow::toggle_full_screen);
	connect(new QShortcut(QKeySequence(Qt::Key_Escape), this), &QShortcut::activated, this, [this]() {
		if (!solo_id_.empty())
			leave_solo();
		else if (isFullScreen())
			toggle_full_screen();
	});

	// Waits to see whether a click is the first half of a double click.
	click_timer_ = new QTimer(this);
	click_timer_->setSingleShot(true);
	connect(click_timer_, &QTimer::timeout, this, [this]() {
		for (auto &t : tiles)
			if (is_solo(t.row->slot_id))
				show_controls(t.row->isHidden());
	});

	top_ = new QWidget;
	auto *top = new QHBoxLayout(top_);
	top->setContentsMargins(0, 0, 0, 0);
	top->addWidget(start_all_btn);
	top->addWidget(stop_all_btn);
	top->addWidget(status);
	top->addStretch();
	top->addWidget(full_btn_);

	empty_ = new QLabel(QString::fromUtf8("Todavía no hay slots. Agregalos desde el panel Multi-Scene Record."));
	empty_->setAlignment(Qt::AlignCenter);
	area_ = new QWidget;
	grid_ = new QGridLayout(area_);
	grid_->setContentsMargins(0, 0, 0, 0);
	grid_->setSpacing(6);

	auto *lay = new QVBoxLayout(this);
	lay->setContentsMargins(6, 6, 6, 6);
	lay->addWidget(top_);
	lay->addWidget(empty_, 1);
	lay->addWidget(area_, 1);

	level_timer_ = new QTimer(this);
	level_timer_->setInterval(50);
	connect(level_timer_, &QTimer::timeout, this, &MultiviewWindow::update_levels);
	level_timer_->start();

	resize(1280, 760);
	restoreGeometry(QSettings("OBS Studio", "multi-scene-record").value("multiview/geometry").toByteArray());
	if (isFullScreen())
		full_btn_->setText("Salir de pantalla completa");
}

void MultiviewWindow::adopt(QWidget *window)
{
	adopted_.push_back(window);
	window->winId(); // both need a native window
	winId();
	window->windowHandle()->setTransientParent(windowHandle());
#ifdef _WIN32
	// Qt applies the new owner the next time the window is shown; it is
	// already visible, so change it now.
	SetWindowLongPtrW(reinterpret_cast<HWND>(window->winId()), GWLP_HWNDPARENT, static_cast<LONG_PTR>(winId()));
#endif
	raise();
	window->raise();
	window->activateWindow();
}

void MultiviewWindow::close_adopted()
{
	// Windows destroys owned windows together with their owner, behind Qt's
	// back. Close it properly before that.
	const auto windows = std::move(adopted_);
	adopted_.clear();
	for (const auto &w : windows)
		if (w)
			w->close();
}

void MultiviewWindow::closeEvent(QCloseEvent *e)
{
	close_adopted();
	QWidget::closeEvent(e);
}

MultiviewWindow::~MultiviewWindow()
{
	slot_monitor::stop_all(); // its only controls go away with this window
	close_adopted();
	QSettings("OBS Studio", "multi-scene-record")
		.setValue("multiview/geometry", solo_id_.empty() ? saveGeometry() : geometry_before_solo_);
}

void MultiviewWindow::toggle_full_screen()
{
	setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void MultiviewWindow::set_tiles(std::vector<SlotTile> next)
{
	// deleteLater: this can run from inside one of a tile's own signals.
	for (auto &t : tiles) {
		t.frame->hide();
		grid_->removeWidget(t.frame);
		t.frame->deleteLater();
	}
	tiles = std::move(next);
	// An empty list only means that the rows are being rebuilt.
	if (!tiles.empty() && !solo_id_.empty() &&
	    std::none_of(tiles.begin(), tiles.end(), [this](const SlotTile &t) { return is_solo(t.row->slot_id); }))
		leave_solo();
	empty_->setVisible(tiles.empty());
	area_->setVisible(!tiles.empty());
	columns_ = 0;
	arrange();
}

void MultiviewWindow::toggle_solo(const std::string &slot_id)
{
	if (is_solo(slot_id)) {
		leave_solo();
		return;
	}
	if (solo_id_.empty()) {
		full_before_solo_ = isFullScreen();
		geometry_before_solo_ = saveGeometry();
	}
	solo_id_ = slot_id;
	columns_ = 0;
	setWindowState(windowState() | Qt::WindowFullScreen);
	arrange();
}

void MultiviewWindow::leave_solo()
{
	if (solo_id_.empty())
		return;
	click_timer_->stop();
	show_controls(true);
	solo_id_.clear();
	columns_ = 0;
	if (!full_before_solo_)
		setWindowState(windowState() & ~Qt::WindowFullScreen);
	arrange();
}

void MultiviewWindow::show_controls(bool visible)
{
	for (auto &t : tiles) {
		if (!is_solo(t.row->slot_id))
			continue;
		t.audio->setVisible(visible);
		t.source->setVisible(visible);
		t.row->setVisible(visible);
	}
}

void MultiviewWindow::picture_clicked()
{
	if (!solo_id_.empty())
		click_timer_->start(QApplication::doubleClickInterval());
}

void MultiviewWindow::picture_double_clicked()
{
	click_timer_->stop();
}

void MultiviewWindow::update_rendering()
{
	for (auto &t : tiles)
		t.preview->set_rendering(!isMinimized() && (solo_id_.empty() || is_solo(t.row->slot_id)));
}

void MultiviewWindow::arrange()
{
	const int n = (int)tiles.size();
	if (!n)
		return;
	const bool solo = !solo_id_.empty();
	top_->setVisible(!solo);
	if (solo && columns_ == 1)
		return;
	if (!columns_) {
		for (auto &t : tiles) {
			t.frame->setVisible(!solo || is_solo(t.row->slot_id));
			t.audio->set_expanded(is_solo(t.row->slot_id));
		}
		update_rendering();
	}
	if (solo) {
		for (auto &t : tiles)
			grid_->removeWidget(t.frame);
		for (int i = 0; i < std::max(grid_->columnCount(), n); ++i)
			grid_->setColumnStretch(i, i == 0);
		for (int i = 0; i < std::max(grid_->rowCount(), n); ++i)
			grid_->setRowStretch(i, i == 0);
		for (auto &t : tiles)
			if (is_solo(t.row->slot_id))
				grid_->addWidget(t.frame, 0, 0);
		columns_ = 1;
		return;
	}
	// The column count that gives the largest 16:9 pictures, keeping enough
	// width for the controls.
	constexpr int kMinTileWidth = 400, kControlsHeight = 104;
	int best = 1;
	double best_width = 0.0;
	for (int c = 1; c <= n; ++c) {
		const int rows = (n + c - 1) / c;
		const double w = (double)width() / c;
		const double h = (double)(height() - 50) / rows - kControlsHeight;
		if (c > 1 && w < kMinTileWidth)
			break;
		const double picture = std::min(w, h * 16.0 / 9.0);
		if (picture > best_width) {
			best_width = picture;
			best = c;
		}
	}
	if (best == columns_)
		return;
	for (auto &t : tiles)
		grid_->removeWidget(t.frame);
	for (int i = 0; i < std::max(grid_->columnCount(), n); ++i)
		grid_->setColumnStretch(i, i < best ? 1 : 0);
	for (int i = 0; i < std::max(grid_->rowCount(), n); ++i)
		grid_->setRowStretch(i, i < (n + best - 1) / best ? 1 : 0);
	for (int i = 0; i < n; ++i)
		grid_->addWidget(tiles[(size_t)i].frame, i / best, i % best);
	columns_ = best;
}

void MultiviewWindow::resizeEvent(QResizeEvent *e)
{
	QWidget::resizeEvent(e);
	arrange();
}

void MultiviewWindow::changeEvent(QEvent *e)
{
	if (e->type() == QEvent::WindowStateChange) {
		full_btn_->setText(isFullScreen() ? "Salir de pantalla completa" : "Pantalla completa");
		update_rendering();
	}
	QWidget::changeEvent(e);
}

// =============================================================================
// dock
// =============================================================================

MultiSceneRecordDock::MultiSceneRecordDock(QWidget *parent) : QWidget(parent)
{
	settings_ = DockSettings::load();
	keep_audio::set_enabled(settings_.keep_audio);

	start_all_btn_ = new QPushButton;
	start_all_btn_->setIcon(glyph(Glyph::Record, kRed));
	stop_all_btn_ = new QPushButton;
	stop_all_btn_->setIcon(glyph(Glyph::Stop, kRed));
	add_btn_ = new QPushButton("+ Agregar");
	connect(start_all_btn_, &QPushButton::clicked, this, &MultiSceneRecordDock::on_start_all);
	connect(stop_all_btn_, &QPushButton::clicked, this, &MultiSceneRecordDock::on_stop_all);
	connect(add_btn_, &QPushButton::clicked, this, &MultiSceneRecordDock::on_add);

	settings_btn_ = icon_button("Ajustes");
	settings_btn_->setObjectName("msrSettings");
	settings_btn_->setIcon(glyph(Glyph::Settings, palette().color(QPalette::ButtonText)));
	connect(settings_btn_, &QToolButton::clicked, this, &MultiSceneRecordDock::on_settings);

	multiview_btn_ = icon_button(QString::fromUtf8("Vista múltiple"));
	multiview_btn_->setObjectName("msrOpenMultiview");
	multiview_btn_->setIcon(glyph(Glyph::Multiview, palette().color(QPalette::ButtonText)));
	connect(multiview_btn_, &QToolButton::clicked, this, &MultiSceneRecordDock::open_multiview);

	auto *top = new QHBoxLayout;
	top->addWidget(start_all_btn_, 1);
	top->addWidget(stop_all_btn_, 1);
	top->addWidget(add_btn_);
	top->addWidget(multiview_btn_);
	top->addWidget(settings_btn_);

	auto *content = new QWidget;
	rows_layout_ = new QVBoxLayout(content);
	rows_layout_->setContentsMargins(0, 0, 0, 0);
	rows_layout_->setSpacing(2);
	empty_label_ = new QLabel(QString::fromUtf8("Todavía no hay slots. Tocá \"+ Agregar\" y elegí una escena."));
	empty_label_->setWordWrap(true);
	empty_label_->setAlignment(Qt::AlignCenter);
	rows_layout_->addWidget(empty_label_);
	rows_layout_->addStretch();

	auto *scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidget(content);
	scroll_ = scroll;

	status_label_ = new QLabel;
	status_label_->setStyleSheet("color:rgb(150,150,150);");

	auto *lay = new QVBoxLayout(this);
	lay->setContentsMargins(6, 6, 6, 6);
	lay->addLayout(top);
	lay->addWidget(scroll, 1);
	lay->addWidget(status_label_);

	// Polled instead of hooked to scene signals: those fire on arbitrary
	// threads and would need reconnecting on every scene change.
	selection_timer_ = new QTimer(this);
	selection_timer_->setInterval(200);
	connect(selection_timer_, &QTimer::timeout, this, &MultiSceneRecordDock::follow_canvas_selection);
	selection_timer_->start();

	tick_timer_ = new QTimer(this);
	tick_timer_->setInterval(1000);
	connect(tick_timer_, &QTimer::timeout, this, [this]() {
		SlotManager::instance().sync_linked_sizes();
		keep_audio::sync();
		slot_monitor::sync();
		refresh();
	});
	tick_timer_->start();

	refresh();
}

void MultiSceneRecordDock::shutdown_ui()
{
	if (selection_timer_)
		selection_timer_->stop();
	if (tick_timer_)
		tick_timer_->stop();
	delete multiview_.data();
}

MultiSceneRecordDock::~MultiSceneRecordDock()
{
	shutdown_ui();
}

SlotRow *MultiSceneRecordDock::make_row(const std::string &id)
{
	auto *r = new SlotRow;
	r->slot_id = id;
	connect(r, &SlotRow::clicked, this, [this, id]() {
		select_row(id);
		select_on_canvas(id);
	});
	connect(r, &SlotRow::double_clicked, this, [this, id]() { on_configure(id); });
	connect(r->rec_btn, &QToolButton::clicked, this, [this, id]() { on_record(id); });
	connect(r->pause_btn, &QToolButton::clicked, this, [this, id]() { on_pause(id); });
	connect(r->horizontal_btn, &QToolButton::clicked, this, [this, id]() { set_orientation(id, true); });
	connect(r->vertical_btn, &QToolButton::clicked, this, [this, id]() { set_orientation(id, false); });
	auto *sizes = new QMenu(r->size_btn);
	for (const SlotSize &p : settings_.sizes) {
		const uint32_t w = p.w, h = p.h;
		connect(sizes->addAction(QString(w > h ? "Horizontal  " : "Vertical  ") + size_text(w, h)),
			&QAction::triggered, this, [this, id, w, h]() { apply_size(id, w, h); });
	}
	sizes->addSeparator();
	connect(sizes->addAction("Editar medidas..."), &QAction::triggered, this, &MultiSceneRecordDock::on_settings);
	r->size_btn->setMenu(sizes);
	connect(r->interact_btn, &QToolButton::clicked, this, [this, id]() { on_interact(id); });
	connect(r->configure_action, &QAction::triggered, this, [this, id]() { on_configure(id); });
	connect(r->replay_action, &QAction::triggered, this, [id]() {
		if (auto s = find_slot(id))
			s->save_replay();
	});
	connect(r->enable_action, &QAction::triggered, this, [this, id]() { on_toggle_enabled(id); });
	connect(r->remove_action, &QAction::triggered, this, [this, id]() { on_remove(id); });
	return r;
}

SlotRow *MultiSceneRecordDock::row_for(const std::string &id) const
{
	for (auto *r : rows_)
		if (r->slot_id == id)
			return r;
	return nullptr;
}

SlotTile MultiSceneRecordDock::make_tile(const std::string &id)
{
	SlotTile t;
	t.frame = new QFrame;
	t.frame->setObjectName("msrTile");
	t.audio = new AudioStrip;
	connect(t.audio->listen_btn, &QToolButton::clicked, this, [this, id]() {
		if (!obs_audio_monitoring_available()) {
			QMessageBox::information(popup_parent(), "Escuchar",
						 QString::fromUtf8("OBS no puede monitorizar audio en este sistema."));
			return;
		}
		slot_monitor::toggle(id, QApplication::keyboardModifiers().testFlag(Qt::ControlModifier));
		refresh();
	});
	t.source = new SourceBar;
	connect(t.source->properties_btn, &QToolButton::clicked, this, [this, id]() { on_properties(id); });
	t.preview = new ScenePreview;
	t.row = make_row(id);
	auto *lay = new QVBoxLayout(t.frame);
	lay->setContentsMargins(3, 3, 3, 0);
	lay->setSpacing(0);
	lay->addWidget(t.audio);
	lay->addWidget(t.source);
	lay->addWidget(t.preview, 1);
	lay->addWidget(t.row);
	t.preview->setToolTip(QString::fromUtf8("Doble clic para interactuar con el navegador"));
	connect(t.audio->expand_btn, &QToolButton::clicked, this, [this, id]() {
		if (multiview_)
			multiview_->toggle_solo(id);
	});
	connect(t.preview, &ScenePreview::double_clicked, this, [this, id]() {
		if (multiview_)
			multiview_->picture_double_clicked();
		on_interact(id);
	});
	connect(t.preview, &ScenePreview::clicked, this, [this, id]() {
		if (multiview_)
			multiview_->picture_clicked();
		select_row(id);
		select_on_canvas(id);
	});
	return t;
}

void MultiSceneRecordDock::open_multiview()
{
	if (!multiview_) {
		multiview_ = new MultiviewWindow;
		connect(multiview_->start_all_btn, &QPushButton::clicked, this, &MultiSceneRecordDock::on_start_all);
		connect(multiview_->stop_all_btn, &QPushButton::clicked, this, &MultiSceneRecordDock::on_stop_all);
		multiview_->set_tiles({});
		refresh();
	}
	if (multiview_->isMinimized())
		multiview_->setWindowState(multiview_->windowState() & ~Qt::WindowMinimized);
	multiview_->show();
	multiview_->raise();
	multiview_->activateWindow();
}

QWidget *MultiSceneRecordDock::popup_parent()
{
	return multiview_ && multiview_->isActiveWindow() ? static_cast<QWidget *>(multiview_.data()) : this;
}

void MultiSceneRecordDock::rebuild_rows()
{
	if (multiview_)
		multiview_->set_tiles({});
	// deleteLater: this can run from inside one of a row's own signals.
	for (auto *r : rows_) {
		r->hide();
		rows_layout_->removeWidget(r);
		r->deleteLater();
	}
	rows_.clear();
}

void MultiSceneRecordDock::refresh()
{
	const auto items = SlotManager::instance().snapshot_slots().items;

	bool same = items.size() == rows_.size();
	for (size_t i = 0; same && i < items.size(); ++i)
		same = items[i]->config().id == rows_[i]->slot_id;
	if (!same) {
		rebuild_rows();
		for (size_t i = 0; i < items.size(); ++i) {
			auto *r = make_row(items[i]->config().id);
			rows_layout_->insertWidget((int)i, r);
			rows_.push_back(r);
		}
		if (!row_for(selected_id_))
			selected_id_.clear();
		empty_label_->setVisible(items.empty());
	}

	if (multiview_ && multiview_->tiles.size() != items.size()) {
		std::vector<SlotTile> tiles;
		for (auto &s : items)
			tiles.push_back(make_tile(s->config().id));
		multiview_->set_tiles(std::move(tiles));
	}

	int startable = 0, running_count = 0, paused_count = 0;
	for (size_t i = 0; i < items.size(); ++i) {
		SceneSlot &s = *items[i];
		const SceneSlot::Config c = s.config();
		const SceneSlot::Config vc = video_config(c);
		const bool running = s.is_running();
		const SceneSlot::Stats st = s.stats();
		running_count += running;
		paused_count += running && st.paused;
		startable += !running && c.enabled;

		const QString scene = QString::fromStdString(c.scene_name);
		const QString name = QString::fromStdString(c.name);
		const QString linked = QString::fromStdString(c.size_source_name);
		const QString tracks = tracks_text(c.audio_tracks);
		const QString size = size_text(vc.width, vc.height);

		QStringList sub;
		if (!c.enabled)
			sub << "Desactivado";
		else if (running && st.paused)
			sub << "En pausa " + time_text(st.recorded_ms);
		else if (running)
			sub << (c.replay_only ? "Replay activo " : "Grabando ") + time_text(st.recorded_ms);
		if (running && st.dropped_frames > 0)
			sub << QString("%1 cuadros perdidos").arg(st.dropped_frames);
		sub << (linked.isEmpty() ? name : linked);
		if (!tracks.isEmpty())
			sub << tracks;

		QString tip =
			QString::fromUtf8(
				"Slot: %1\nEscena: %2\nTamaño según: %3\nAudio: %4\nVideo: %5 a %6 fps, %7\nCarpeta: %8")
				.arg(name, scene, linked.isEmpty() ? "manual" : linked, tracks, size)
				.arg((double)vc.fps_num / (vc.fps_den ? vc.fps_den : 1), 0, 'g', 4)
				.arg(QString::fromStdString(vc.video_encoder_id), QString::fromStdString(c.path));
		if (running)
			tip += QString("\nCuadros: %1 (%2 perdidos), %3 kbps")
				       .arg(st.total_frames)
				       .arg(st.dropped_frames)
				       .arg(qRound(st.kbps));
		if (st.encoder_fallback)
			tip += QString::fromUtf8("\nEl encoder elegido no está disponible: se usa x264");

		const bool horizontal = vc.width >= vc.height;
		const bool interactive = !interactive_sources(c).empty();
		std::vector<SlotRow *> views = {rows_[i]};
		if (multiview_) {
			SlotTile &t = multiview_->tiles[i];
			views.push_back(t.row);
			// A slot that borrows an encoder records its owner's picture.
			t.preview->set_target(vc.scene_name, vc.width, vc.height);
			t.audio->set_state(c, tracks, running && !st.paused, slot_monitor::is_on(c.id));
			t.source->set_slot(c);
			const int look = running ? (st.paused ? 3 : 2) : c.id == selected_id_ ? 1 : 0;
			if (look != t.look) {
				t.look = look;
				const char *border[] = {"rgb(60,60,60)", "rgb(90,140,255)", "rgb(232,72,72)",
							"rgb(230,160,50)"};
				t.frame->setStyleSheet(QString("#msrTile{border:3px solid %1;}").arg(border[look]));
			}
		}
		for (SlotRow *r : views) {
			r->set_texts(scene.isEmpty() ? name : scene, sub.join(QString::fromUtf8(" \xc2\xb7 ")));
			r->setToolTip(tip);
			r->set_look(c.id == selected_id_, running, running && st.paused, c.enabled, cooling_down(c.id));
			const QColor on = palette().color(QPalette::ButtonText);
			const QColor off(110, 110, 110);
			if (r->property("horizontal") != QVariant(horizontal)) {
				r->setProperty("horizontal", horizontal);
				r->horizontal_btn->setIcon(glyph(Glyph::Horizontal, horizontal ? on : off));
				r->vertical_btn->setIcon(glyph(Glyph::Vertical, horizontal ? off : on));
			}
			r->size_btn->setText(size);
			// A slot already paused keeps the button, so it can be resumed.
			r->pause_btn->setVisible(settings_.allow_pause || (running && st.paused));
			r->interact_btn->setVisible(interactive);
			r->configure_action->setEnabled(!running);
			r->replay_action->setVisible(c.replay_enabled);
			r->replay_action->setEnabled(running && !st.paused);
			r->enable_action->setText(c.enabled ? "Desactivar slot" : "Activar slot");
			r->enable_action->setEnabled(!running);
			r->remove_action->setEnabled(!running);
		}
	}

	start_all_btn_->setText(running_count ? QString::fromUtf8("Grabar los demás (%1)").arg(startable)
					      : QString("Grabar todo (%1)").arg(startable));
	start_all_btn_->setEnabled(startable > 0);
	stop_all_btn_->setText(QString("Detener todo (%1)").arg(running_count));
	stop_all_btn_->setEnabled(running_count > 0);
	status_label_->setText(
		!running_count ? QString("Listo para grabar")
		: paused_count ? QString("%1 grabando, %2 en pausa").arg(running_count - paused_count).arg(paused_count)
			       : QString("%1 grabando").arg(running_count));
	if (multiview_) {
		multiview_->start_all_btn->setText(start_all_btn_->text());
		multiview_->start_all_btn->setEnabled(startable > 0);
		multiview_->stop_all_btn->setText(stop_all_btn_->text());
		multiview_->stop_all_btn->setEnabled(running_count > 0);
		multiview_->status->setText(status_label_->text());
	}
}

// -----------------------------------------------------------------------------
// actions
// -----------------------------------------------------------------------------

void MultiSceneRecordDock::on_add()
{
	SceneSlot::Config c;
	c.name = "Slot " + std::to_string(SlotManager::instance().slot_count() + 1);
	SlotEditor dlg(popup_parent(), c);
	if (dlg.exec() == QDialog::Accepted) {
		SlotManager::instance().add_slot(dlg.result());
		refresh();
	}
}

void MultiSceneRecordDock::on_settings()
{
	if (!edit_settings(popup_parent(), settings_))
		return;
	settings_.save();
	keep_audio::set_enabled(settings_.keep_audio);
	rebuild_rows(); // the size menus are built with the rows
	refresh();
}

void MultiSceneRecordDock::on_start_all()
{
	// Started one by one rather than through start_selected(): that also
	// makes slots added later start recording on their own.
	QStringList failed;
	for (auto &s : SlotManager::instance().snapshot_slots().items)
		if (s->config().enabled && !s->is_running() && !s->start())
			failed << QString::fromStdString(s->config().scene_name);
	refresh();
	if (!failed.isEmpty())
		QMessageBox::warning(popup_parent(), "No se pudo grabar",
				     QString::fromUtf8("No empezaron estas escenas:\n\n%1\n\n"
						       "Revisá en Configurar que la carpeta de salida exista.")
					     .arg(failed.join("\n")));
}

void MultiSceneRecordDock::on_stop_all()
{
	std::vector<std::shared_ptr<SceneSlot>> running;
	for (auto &s : SlotManager::instance().snapshot_slots().items)
		if (s->is_running())
			running.push_back(s);
	// Recordings here start and end at different times, so a stray click
	// must not cut all of them.
	if (running.size() > 1 &&
	    QMessageBox::question(popup_parent(), "Detener todo",
				  QString::fromUtf8("¿Detener las %1 grabaciones?").arg(running.size())) !=
		    QMessageBox::Yes)
		return;
	for (auto &s : running) {
		const std::string id = s->config().id;
		show_stopping(id);
		s->stop();
		start_cooldown(id);
	}
	refresh();
}

constexpr int kCooldownMs = 1000; // above the slowest usual double click

bool MultiSceneRecordDock::cooling_down(const std::string &key) const
{
	const auto it = cooldown_until_ns_.find(key);
	return it != cooldown_until_ns_.end() && os_gettime_ns() < it->second;
}

void MultiSceneRecordDock::start_cooldown(const std::string &key)
{
	cooldown_until_ns_[key] = os_gettime_ns() + (uint64_t)kCooldownMs * 1000000;
	QTimer::singleShot(kCooldownMs + 20, this, &MultiSceneRecordDock::refresh);
}

void MultiSceneRecordDock::show_stopping(const std::string &id)
{
	// Stopping blocks the UI until the file is closed: paint this first.
	std::vector<SlotRow *> views = {row_for(id)};
	if (multiview_)
		for (auto &t : multiview_->tiles)
			if (t.row->slot_id == id)
				views.push_back(t.row);
	for (auto *r : views) {
		if (!r)
			continue;
		r->set_texts(r->title_text(), "Deteniendo...");
		r->repaint();
	}
}

void MultiSceneRecordDock::on_record(const std::string &id)
{
	if (cooling_down(id))
		return;
	select_row(id);
	auto s = find_slot(id);
	if (!s)
		return;
	if (s->is_running()) {
		show_stopping(id);
		s->stop();
		start_cooldown(id);
	} else if (!s->config().enabled) {
		QMessageBox::information(popup_parent(), "Slot desactivado",
					 QString::fromUtf8("Activalo desde el menú de opciones de la fila."));
	} else if (!s->start()) {
		QMessageBox::warning(popup_parent(), "No se pudo grabar",
				     QString::fromUtf8("Revisá en Configurar que la escena y la carpeta de "
						       "salida existan. El detalle está en el registro de OBS."));
	} else {
		start_cooldown(id);
	}
	refresh();
}

void MultiSceneRecordDock::on_pause(const std::string &id)
{
	const std::string key = id + "/pause";
	if (cooling_down(key))
		return;
	select_row(id);
	auto s = find_slot(id);
	if (!s || !s->is_running())
		return;
	switch (SlotManager::instance().pause_slot(id, !s->is_paused())) {
	case SlotManager::PauseResult::Ok:
		start_cooldown(key);
		break;
	case SlotManager::PauseResult::SharedEncoder:
		QMessageBox::information(popup_parent(), "No se puede pausar",
					 QString::fromUtf8("Este slot comparte encoder con otro que está grabando: "
							   "se pausarían los dos. Elegí un encoder propio en "
							   "Configurar para poder pausarlo por separado."));
		break;
	case SlotManager::PauseResult::Unavailable:
		QMessageBox::information(popup_parent(), "No se puede pausar",
					 QString::fromUtf8("Este slot no tiene una grabación continua en curso."));
		break;
	}
	refresh();
}

// An Interact or Properties window of OBS, if one is open.
static QWidget *source_window(const char *class_name = nullptr)
{
	for (auto *w : QApplication::topLevelWidgets())
		if (w->isVisible() &&
		    (class_name ? w->inherits(class_name)
				: w->inherits("OBSBasicInteraction") || w->inherits("OBSBasicProperties")))
			return w;
	return nullptr;
}

void MultiSceneRecordDock::attach_window_to_multiview(const char *class_name)
{
	// OBS makes these windows belong to its main window. Windows raises
	// both together, and the main window then covers the multiview.
	QWidget *w = source_window(class_name);
	if (!w || !multiview_)
		return;
	multiview_->adopt(w);
	connect(w, &QObject::destroyed, multiview_.data(), [this]() {
		// Let the system finish choosing the next active window first.
		QTimer::singleShot(50, this, [this]() {
			// OBS replaces the window when another source is opened.
			if (!multiview_ || multiview_->isMinimized() || source_window())
				return;
			multiview_->raise();
			multiview_->activateWindow();
		});
	});
}

// Asks which one when there are several. Empty if cancelled.
static std::string choose_source(const std::vector<size_link::SourceItem> &sources, QWidget *parent)
{
	if (sources.size() == 1)
		return sources.front().name;
	QMenu menu(parent);
	for (const auto &src : sources)
		menu.addAction(QString::fromStdString(src.name).replace("&", "&&"))
			->setData(QString::fromStdString(src.name));
	const QAction *picked = menu.exec(QCursor::pos());
	return picked ? picked->data().toString().toStdString() : std::string();
}

void MultiSceneRecordDock::on_properties(const std::string &id)
{
	select_row(id);
	auto s = find_slot(id);
	if (!s)
		return;
	const SceneSlot::Config c = s->config();
	std::vector<size_link::SourceItem> sources;
	for (auto &item : size_link::list_sources(c.scene_name, true)) {
		if (!item.visible)
			continue;
		if (item.uuid == c.size_source_uuid) {
			sources = {item};
			break;
		}
		sources.push_back(std::move(item));
	}
	if (sources.empty())
		return;
	const std::string name = choose_source(sources, popup_parent());
	if (obs_source_t *src = name.empty() ? nullptr : obs_get_source_by_name(name.c_str())) {
		obs_frontend_open_source_properties(src);
		obs_source_release(src);
		attach_window_to_multiview("OBSBasicProperties");
	}
}

void MultiSceneRecordDock::on_interact(const std::string &id)
{
	const bool from_multiview = multiview_ && multiview_->isActiveWindow();
	select_row(id);
	auto s = find_slot(id);
	if (!s)
		return;
	const auto sources = interactive_sources(s->config());
	if (sources.empty())
		return;
	const std::string name = choose_source(sources, popup_parent());
	if (obs_source_t *src = obs_get_source_by_name(name.c_str())) {
		obs_frontend_open_source_interaction(src);
		obs_source_release(src);
		if (from_multiview)
			attach_window_to_multiview("OBSBasicInteraction");
	}
}

void MultiSceneRecordDock::on_configure(const std::string &id)
{
	select_row(id);
	auto s = find_slot(id);
	if (!s)
		return;
	if (s->is_running()) {
		// Saving the editor restarts the slot, which would split the file.
		QMessageBox::information(popup_parent(), "Slot en uso",
					 QString::fromUtf8("Detené la grabación para configurarlo."));
		return;
	}
	SlotEditor dlg(popup_parent(), s->config());
	if (dlg.exec() == QDialog::Accepted) {
		// The slot list can be rebuilt while the dialog is open; the manager
		// re-resolves the id and refuses when it is gone.
		if (!SlotManager::instance().update_slot_by_id(id, dlg.result()))
			QMessageBox::warning(
				popup_parent(), "Los slots cambiaron",
				QString::fromUtf8("No se aplicaron los cambios porque el slot ya no existe."));
		refresh();
	}
}

void MultiSceneRecordDock::on_toggle_enabled(const std::string &id)
{
	auto s = find_slot(id);
	if (s && !s->is_running())
		SlotManager::instance().set_slot_enabled_by_id(id, !s->config().enabled);
	refresh();
}

void MultiSceneRecordDock::on_remove(const std::string &id)
{
	auto s = find_slot(id);
	if (!s || s->is_running())
		return;
	if (QMessageBox::question(popup_parent(), "Eliminar slot",
				  QString::fromUtf8("¿Eliminar \"%1\"? Los videos ya grabados no se borran.")
					  .arg(QString::fromStdString(s->config().name))) != QMessageBox::Yes)
		return;
	SlotManager::instance().remove_slot_by_id(id);
	refresh();
}

void MultiSceneRecordDock::set_orientation(const std::string &id, bool horizontal)
{
	auto s = find_slot(id);
	if (!s)
		return;
	const SceneSlot::Config c = video_config(s->config());
	if ((c.width >= c.height) == horizontal) {
		select_row(id);
		return;
	}
	const SlotSize &size = horizontal ? settings_.default_horizontal : settings_.default_vertical;
	apply_size(id, size.w, size.h);
}

void MultiSceneRecordDock::apply_size(const std::string &id, uint32_t width, uint32_t height)
{
	select_row(id);
	switch (SlotManager::instance().apply_size_preset(id, width, height)) {
	case SlotManager::SizePresetResult::Recording:
		QMessageBox::information(popup_parent(), "Escena en uso",
					 QString::fromUtf8("Detené la grabación antes de cambiar la medida."));
		break;
	case SlotManager::SizePresetResult::NotFound:
		QMessageBox::warning(popup_parent(), "Fuente no encontrada",
				     QString::fromUtf8("La fuente enlazada no está en la escena de este slot, o ahora "
						       "no tiene imagen. Revisala en Configurar."));
		break;
	case SlotManager::SizePresetResult::NotResizable:
		QMessageBox::information(popup_parent(), "Medida enlazada",
					 QString::fromUtf8(
						 "Este slot copia el tamaño del lienzo o de una fuente que el "
						 "plugin no puede cambiar, como una ventana.\n\nPara usar estas "
						 "medidas, elegí un navegador o (manual) en Configurar, "
						 "Match size to."));
		break;
	case SlotManager::SizePresetResult::Ok:
		// OBS applies the browser's new size on its next frame.
		QTimer::singleShot(150, this, [this]() {
			SlotManager::instance().sync_linked_sizes();
			refresh();
		});
		break;
	}
}

// -----------------------------------------------------------------------------
// selection
// -----------------------------------------------------------------------------

void MultiSceneRecordDock::select_row(const std::string &id)
{
	if (id == selected_id_)
		return;
	selected_id_ = id;
	refresh();
	if (auto *r = row_for(id))
		static_cast<QScrollArea *>(scroll_)->ensureWidgetVisible(r, 0, 0);
}

namespace {

struct CanvasSelection {
	int count = 0;
	std::string uuid;
	std::string scene_name; // set when the selected source is itself a scene
};

bool collect_selected(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *sel = static_cast<CanvasSelection *>(param);
	if (obs_sceneitem_is_group(item))
		obs_sceneitem_group_enum_items(item, collect_selected, param);
	if (!obs_sceneitem_selected(item))
		return true;
	obs_source_t *src = obs_sceneitem_get_source(item);
	const char *uuid = src ? obs_source_get_uuid(src) : nullptr;
	if (!uuid)
		return true;
	++sel->count;
	sel->uuid = uuid;
	const char *name = obs_source_get_name(src);
	sel->scene_name = obs_scene_from_source(src) && name ? name : "";
	return true;
}

constexpr int kNoMatch = 4;

// How well a source stands for a slot, best first: the slot's linked source,
// the slot's scene itself (nested), any source inside the slot's
// scene. Rank 3 is for the caller: see follow_canvas_selection.
int match_rank(const SceneSlot::Config &c, const std::vector<size_link::SourceItem> &sources, const std::string &uuid,
	       const std::string &scene_name)
{
	if (!c.size_source_uuid.empty() && c.size_source_uuid == uuid)
		return 0;
	if (!scene_name.empty())
		return c.scene_name == scene_name ? 1 : kNoMatch;
	for (const auto &b : sources)
		if (b.uuid == uuid)
			return 2;
	return kNoMatch;
}

struct CanvasTarget {
	SceneSlot::Config cfg;
	std::vector<size_link::SourceItem> sources;
	std::vector<obs_sceneitem_t *> items; // referenced
	size_t best = 0;
	int best_rank = kNoMatch;
	int best_ties = 0;
	std::string best_uuid;
};

bool collect_targets(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *t = static_cast<CanvasTarget *>(param);
	if (obs_sceneitem_is_group(item))
		obs_sceneitem_group_enum_items(item, collect_targets, param);
	obs_source_t *src = obs_sceneitem_get_source(item);
	const char *uuid = src ? obs_source_get_uuid(src) : nullptr;
	const char *name = src ? obs_source_get_name(src) : nullptr;
	if (!uuid || !name)
		return true;
	const int rank = match_rank(t->cfg, t->sources, uuid, obs_scene_from_source(src) ? name : "");
	if (rank < kNoMatch && rank == t->best_rank)
		++t->best_ties;
	if (rank < t->best_rank) {
		t->best_ties = 0;
		t->best_rank = rank;
		t->best = t->items.size();
		t->best_uuid = uuid;
	}
	obs_sceneitem_addref(item);
	t->items.push_back(item);
	return true;
}

} // namespace

void MultiSceneRecordDock::follow_canvas_selection()
{
	if (!isVisible())
		return;
	obs_source_t *scene = edited_scene();
	if (!scene)
		return;
	CanvasSelection sel;
	if (obs_scene_t *sc = obs_scene_from_source(scene))
		obs_scene_enum_items(sc, collect_selected, &sel);
	const char *edited = obs_source_get_name(scene);
	const std::string edited_name = edited ? edited : "";
	obs_source_release(scene);

	// Nothing or several sources selected: ambiguous, keep the current row.
	const std::string uuid = sel.count == 1 ? sel.uuid : std::string();
	if (uuid == last_canvas_uuid_)
		return;
	last_canvas_uuid_ = uuid;
	if (uuid.empty())
		return;

	std::string best;
	int best_rank = kNoMatch;
	for (auto &s : SlotManager::instance().snapshot_slots().items) {
		const SceneSlot::Config c = s->config();
		int rank = match_rank(c, size_link::list_sources(c.scene_name), uuid, sel.scene_name);
		// A slot that records the scene being edited contains everything in
		// it, so a slot dedicated to the source's own scene goes first.
		if (rank == 2 && c.scene_name == edited_name)
			rank = 3;
		// On a tie keep the row the user is already on.
		if (rank < best_rank || (rank < kNoMatch && rank == best_rank && c.id == selected_id_)) {
			best = c.id;
			best_rank = rank;
		}
	}
	if (!best.empty())
		select_row(best);
}

void MultiSceneRecordDock::select_on_canvas(const std::string &id)
{
	auto s = find_slot(id);
	obs_source_t *scene = s ? edited_scene() : nullptr;
	if (!scene)
		return;
	CanvasTarget t;
	t.cfg = s->config();
	t.sources = size_link::list_sources(t.cfg.scene_name);
	if (obs_scene_t *sc = obs_scene_from_source(scene))
		obs_scene_enum_items(sc, collect_targets, &t);
	// Selected after the enumeration, so no scene lock is held while OBS
	// reacts to the change. The preview selection is left alone when this
	// scene does not contain the slot's source.
	// With no linked source and several candidates there is no right pick.
	if (t.best_rank < 2 || (t.best_rank == 2 && t.best_ties == 0)) {
		last_canvas_uuid_ = t.best_uuid;
		for (size_t i = 0; i < t.items.size(); ++i)
			obs_sceneitem_select(t.items[i], i == t.best);
	}
	for (auto *item : t.items)
		obs_sceneitem_release(item);
	obs_source_release(scene);
}
