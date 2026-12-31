#include "ui-dock.hpp"
#include "ui-slot-editor.hpp"
#include "manager.hpp"

#include <obs.h>
#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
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
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace {

const std::vector<SlotSize> kBuiltinSizes = {{1920, 1080}, {810, 1080}, {720, 960}, {540, 960}};

const QColor kRed(232, 72, 72);
const QColor kAmber(230, 160, 50);

enum class Glyph { Record, Stop, Pause, Resume, Horizontal, Vertical, Settings };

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
	lay->addWidget(pause_box);
	lay->addWidget(size_box);
	lay->addWidget(buttons);
	if (dlg.exec() != QDialog::Accepted)
		return false;
	d.allow_pause = pause->isChecked();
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
// dock
// =============================================================================

MultiSceneRecordDock::MultiSceneRecordDock(QWidget *parent) : QWidget(parent)
{
	settings_ = DockSettings::load();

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

	auto *top = new QHBoxLayout;
	top->addWidget(start_all_btn_, 1);
	top->addWidget(stop_all_btn_, 1);
	top->addWidget(add_btn_);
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
		refresh();
	});
	tick_timer_->start();

	refresh();
}

void MultiSceneRecordDock::stop_timer()
{
	if (selection_timer_)
		selection_timer_->stop();
	if (tick_timer_)
		tick_timer_->stop();
}

MultiSceneRecordDock::~MultiSceneRecordDock()
{
	stop_timer();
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

void MultiSceneRecordDock::rebuild_rows()
{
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

	int startable = 0, running_count = 0, paused_count = 0;
	for (size_t i = 0; i < items.size(); ++i) {
		SceneSlot &s = *items[i];
		SlotRow *r = rows_[i];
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
		r->set_texts(scene.isEmpty() ? name : scene, sub.join(QString::fromUtf8(" \xc2\xb7 ")));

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
		r->setToolTip(tip);

		r->set_look(c.id == selected_id_, running, running && st.paused, c.enabled, cooling_down(c.id));
		const bool horizontal = vc.width >= vc.height;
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
		r->configure_action->setEnabled(!running);
		r->replay_action->setVisible(c.replay_enabled);
		r->replay_action->setEnabled(running && !st.paused);
		r->enable_action->setText(c.enabled ? "Desactivar slot" : "Activar slot");
		r->enable_action->setEnabled(!running);
		r->remove_action->setEnabled(!running);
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
}

// -----------------------------------------------------------------------------
// actions
// -----------------------------------------------------------------------------

void MultiSceneRecordDock::on_add()
{
	SceneSlot::Config c;
	c.name = "Slot " + std::to_string(SlotManager::instance().slot_count() + 1);
	SlotEditor dlg(this, c);
	if (dlg.exec() == QDialog::Accepted) {
		SlotManager::instance().add_slot(dlg.result());
		refresh();
	}
}

void MultiSceneRecordDock::on_settings()
{
	if (!edit_settings(this, settings_))
		return;
	settings_.save();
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
		QMessageBox::warning(this, "No se pudo grabar",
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
	    QMessageBox::question(this, "Detener todo",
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
	if (auto *r = row_for(id)) {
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
		QMessageBox::information(this, "Slot desactivado",
					 QString::fromUtf8("Activalo desde el menú de opciones de la fila."));
	} else if (!s->start()) {
		QMessageBox::warning(this, "No se pudo grabar",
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
		QMessageBox::information(this, "No se puede pausar",
					 QString::fromUtf8("Este slot comparte encoder con otro que está grabando: "
							   "se pausarían los dos. Elegí un encoder propio en "
							   "Configurar para poder pausarlo por separado."));
		break;
	case SlotManager::PauseResult::Unavailable:
		QMessageBox::information(this, "No se puede pausar",
					 QString::fromUtf8("Este slot no tiene una grabación continua en curso."));
		break;
	}
	refresh();
}

void MultiSceneRecordDock::on_configure(const std::string &id)
{
	select_row(id);
	auto s = find_slot(id);
	if (!s)
		return;
	if (s->is_running()) {
		// Saving the editor restarts the slot, which would split the file.
		QMessageBox::information(this, "Slot en uso",
					 QString::fromUtf8("Detené la grabación para configurarlo."));
		return;
	}
	SlotEditor dlg(this, s->config());
	if (dlg.exec() == QDialog::Accepted) {
		// The slot list can be rebuilt while the dialog is open; the manager
		// re-resolves the id and refuses when it is gone.
		if (!SlotManager::instance().update_slot_by_id(id, dlg.result()))
			QMessageBox::warning(
				this, "Los slots cambiaron",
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
	if (QMessageBox::question(this, "Eliminar slot",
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
		QMessageBox::information(this, "Escena en uso",
					 QString::fromUtf8("Detené la grabación antes de cambiar la medida."));
		break;
	case SlotManager::SizePresetResult::NotFound:
		QMessageBox::warning(this, "Fuente no encontrada",
				     QString::fromUtf8("La fuente enlazada no está en la escena de este slot, o ahora "
						       "no tiene imagen. Revisala en Configurar."));
		break;
	case SlotManager::SizePresetResult::NotResizable:
		QMessageBox::information(this, "Medida enlazada",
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
