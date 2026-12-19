// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * flaudio.cpp - arrastar áudio para o Song Editor, detecção de BPM e editor de clipe de áudio
 * (parte do módulo libflstyle.so; ver flstyle.cpp)
 *
 *  - Soltar um arquivo de áudio no Song Editor cria um clipe de áudio numa faixa de amostra
 *    (comportamento original, mantido), na posição do mouse.
 *  - Soltar um arquivo de áudio no Pattern Editor (sequencer nativo) cria um canal
 *    InstrumentTrack + AudioFileProcessor com clipes de passos (16 passos) para fazer patterns.
 *    Antes disso o BPM do arquivo é estimado e você escolhe: ajustar ao BPM do projeto
 *    (cria uma cópia esticada) ou manter como está.
 *  - Clique duplo num clipe de áudio abre uma janela com BPM, tom (pitch), ganho, normalizar,
 *    reverter e fades. Os ajustes são renderizados em arquivos novos (o original nunca é
 *    alterado) e dá para restaurar o original.
 */
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QCursor>
#include <QDialog>
#include <QDir>
#include <QDomDocument>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDrag>
#include <QDropEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QProgressBar>
#include <QProgressDialog>
#include <QScrollArea>
#include <QScrollBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <thread>

#include "fldsp.h"
#include "flrack.h"

#include "ComboBox.h"
#include "ComboBoxModel.h"
#include "Clip.h"
#include "ClipView.h"
#include "Engine.h"
#include "PathUtil.h"
#include "Rubberband.h"
#include "Song.h"
#include <cstring>
#include "TimePos.h"
#include "Track.h"
#include "TrackContainer.h"
#include "TrackContainerView.h"
#include "TrackView.h"

using namespace lmms;
using namespace lmms::gui;

namespace
{

bool debugOn()
{
	static const bool d = qEnvironmentVariableIsSet("LMMS_FLSTYLE_DEBUG");
	return d;
}
#define LOG(...) do { if (debugOn()) { std::fprintf(stderr, "[flaudio] " __VA_ARGS__); std::fputc('\n', stderr); } } while (0)

// "match" / "keep": responde os diálogos sozinho (usado nos testes automáticos)
QString autoMode() { return qEnvironmentVariable("LMMS_FLSTYLE_AUTO"); }

QWidget* ancestorInheriting(QWidget* w, const char* cls)
{
	for (; w; w = w->parentWidget()) { if (w->inherits(cls)) { return w; } }
	return nullptr;
}

QWidget* mainWindow()
{
	for (QWidget* w : QApplication::topLevelWidgets())
	{
		if (w->inherits("lmms::gui::MainWindow")) { return w; }
	}
	return nullptr;
}

const QStringList& audioExtensions()
{
	static const QStringList e{"wav", "flac", "ogg", "mp3", "aif", "aiff", "au", "opus"};
	return e;
}

bool isAudioFile(const QString& path)
{
	return audioExtensions().contains(QFileInfo(path).suffix().toLower()) && QFileInfo(path).isFile();
}

QStringList audioPathsFromMime(const QMimeData* md)
{
	QStringList out;
	if (!md) { return out; }
	if (md->hasUrls())
	{
		for (const QUrl& u : md->urls()) { if (u.isLocalFile() && isAudioFile(u.toLocalFile())) { out << u.toLocalFile(); } }
	}
	if (out.isEmpty() && md->hasFormat("application/x-lmms-stringpair"))
	{
		const QString pair = QString::fromUtf8(md->data("application/x-lmms-stringpair"));
		if (pair.section(':', 0, 0) == "samplefile")
		{
			const QString p = PathUtil::toAbsolute(pair.section(':', 1, -1));
			if (isAudioFile(p)) { out << p; }
		}
	}
	return out;
}

double projectBpm() { return double(Engine::getSong()->getTempo()); }

// ticks de uma duração em segundos, no andamento do projeto (48 ticks por tempo)
int ticksForSeconds(double sec) { return std::max(1, int(std::llround(sec * projectBpm() * double(TimePos::ticksPerBar()) / 240.0))); }

// ------------------------------------------------------------ arquivos processados

QString processedDir()
{
	const QString base = QDir::cleanPath(PathUtil::baseLocation(PathUtil::Base::UserSample));
	const QString dir = base + "/FL-style";
	QDir().mkpath(dir);
	return dir;
}

struct EditSettings
{
	fldsp::ProcessSettings proc;
	double srcBpm = 0.0;     // BPM do arquivo original (estimado ou informado)
	double targetBpm = 0.0;  // BPM alvo usado no render (0 = não esticado)
	int tempoMode = 0;       // 0 manter, 1 projeto, 2 personalizado
	int semitones = 0, cents = 0;
};

QString settingsKey(const QString& original, const EditSettings& e)
{
	const QFileInfo fi(original);
	const QString s = QString("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10")
		.arg(fi.absoluteFilePath()).arg(fi.size()).arg(fi.lastModified().toSecsSinceEpoch())
		.arg(e.proc.timeRatio, 0, 'f', 6).arg(e.proc.semitones, 0, 'f', 4).arg(e.proc.gainDb, 0, 'f', 2)
		.arg(e.proc.normalize).arg(e.proc.reverse).arg(e.proc.fadeInMs, 0, 'f', 1).arg(e.proc.fadeOutMs, 0, 'f', 1);
	return QString(QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Sha1).toHex().left(10));
}

QString outputPathFor(const QString& original, const EditSettings& e)
{
	return processedDir() + "/" + QFileInfo(original).completeBaseName() + "__" + settingsKey(original, e) + ".wav";
}

QString sidecarFor(const QString& wav) { return wav + ".flstyle.json"; }

void writeSidecar(const QString& wav, const QString& original, const EditSettings& e)
{
	QJsonObject o;
	o["original"] = original;
	o["srcBpm"] = e.srcBpm;
	o["targetBpm"] = e.targetBpm;
	o["tempoMode"] = e.tempoMode;
	o["timeRatio"] = e.proc.timeRatio;
	o["semitones"] = e.semitones;
	o["cents"] = e.cents;
	o["gainDb"] = e.proc.gainDb;
	o["normalize"] = e.proc.normalize;
	o["reverse"] = e.proc.reverse;
	o["fadeInMs"] = e.proc.fadeInMs;
	o["fadeOutMs"] = e.proc.fadeOutMs;
	QFile f(sidecarFor(wav));
	if (f.open(QIODevice::WriteOnly)) { f.write(QJsonDocument(o).toJson()); }
}

// Se `path` é um arquivo gerado por nós, devolve o original e os ajustes.
bool readSidecar(const QString& wav, QString* original, EditSettings* e)
{
	QFile f(sidecarFor(wav));
	if (!f.open(QIODevice::ReadOnly)) { return false; }
	const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
	if (o["original"].toString().isEmpty()) { return false; }
	*original = o["original"].toString();
	e->srcBpm = o["srcBpm"].toDouble();
	e->targetBpm = o["targetBpm"].toDouble();
	e->tempoMode = o["tempoMode"].toInt();
	e->proc.timeRatio = o["timeRatio"].toDouble(1.0);
	e->semitones = o["semitones"].toInt();
	e->cents = o["cents"].toInt();
	e->proc.semitones = e->semitones + e->cents / 100.0;
	e->proc.gainDb = o["gainDb"].toDouble();
	e->proc.normalize = o["normalize"].toBool();
	e->proc.reverse = o["reverse"].toBool();
	e->proc.fadeInMs = o["fadeInMs"].toDouble();
	e->proc.fadeOutMs = o["fadeOutMs"].toDouble();
	return true;
}

// ------------------------------------------------------------ processamento com progresso

// Roda o processamento numa thread, mostrando uma barra de progresso modal.
bool runProcess(QWidget* parent, const QString& label, const fldsp::AudioData& in, const fldsp::ProcessSettings& s,
	fldsp::AudioData& out, QString* err)
{
	std::atomic<int> progress{0};
	std::atomic<bool> done{false}, cancel{false};
	bool ok = false;
	std::string e;
	std::thread th([&]() {
		ok = fldsp::processAudio(in, s, out, &progress, &cancel, &e);
		done = true;
	});

	QProgressDialog dlg(label, QObject::tr("Cancelar"), 0, 100, parent);
	dlg.setObjectName("flstyleProgress");
	dlg.setWindowModality(Qt::WindowModal);
	dlg.setMinimumDuration(0);
	dlg.setAutoClose(false);
	dlg.setAutoReset(false);
	dlg.show();
	QObject::connect(&dlg, &QProgressDialog::canceled, [&]() { cancel = true; });
	while (!done)
	{
		dlg.setValue(progress.load());
		QApplication::processEvents(QEventLoop::AllEvents, 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
	}
	th.join();
	dlg.close();
	if (!ok && err) { *err = QString::fromStdString(e); }
	return ok;
}

// ------------------------------------------------------------ diálogo do drop

enum class DropChoice { Cancel, Keep, Match };

DropChoice askDropChoice(QWidget* parent, const QString& fileName, double durationSec, const fldsp::BpmResult& det,
	double projBpm, double* srcBpm)
{
	*srcBpm = det.bpm;
	if (autoMode() == "match") { return DropChoice::Match; }
	if (autoMode() == "keep") { return DropChoice::Keep; }

	QDialog dlg(parent);
	dlg.setObjectName("flstyleDropDialog");
	dlg.setWindowTitle(QObject::tr("Áudio adicionado ao projeto"));
	auto* lay = new QVBoxLayout(&dlg);
	auto* title = new QLabel(QObject::tr("<b>%1</b><br>Duração: %2 s").arg(fileName.toHtmlEscaped()).arg(durationSec, 0, 'f', 2));
	lay->addWidget(title);

	auto* form = new QFormLayout;
	auto* spin = new QDoubleSpinBox;
	spin->setObjectName("srcBpm");
	spin->setRange(20.0, 400.0);
	spin->setDecimals(2);
	spin->setSingleStep(0.5);
	spin->setValue(det.bpm);
	auto* half = new QPushButton("÷2");
	auto* dbl = new QPushButton("×2");
	half->setFixedWidth(40);
	dbl->setFixedWidth(40);
	half->setAutoDefault(false);
	dbl->setAutoDefault(false);
	dlg.setMinimumWidth(560);
	auto* row = new QHBoxLayout;
	row->addWidget(spin, 1);
	row->addWidget(half);
	row->addWidget(dbl);
	form->addRow(QObject::tr("BPM do arquivo (estimado):"), row);

	auto* bars = new QComboBox;
	bars->addItem(QObject::tr("(automático)"), 0);
	for (int b : {1, 2, 4, 8, 16, 32}) { bars->addItem(QObject::tr("%1 compasso(s)").arg(b), b); }
	form->addRow(QObject::tr("O arquivo tem:"), bars);
	form->addRow(QObject::tr("BPM do projeto:"), new QLabel(QString("<b>%1</b>").arg(projBpm, 0, 'f', 0)));
	lay->addLayout(form);

	auto* info = new QLabel;
	info->setWordWrap(true);
	lay->addWidget(info);
	auto refresh = [=]() {
		const double f = spin->value() / projBpm; // duração nova / duração original
		info->setText(QObject::tr("Ajustar cria uma cópia com %1% da duração original (o original não é alterado).")
			.arg(100.0 * f, 0, 'f', 1));
	};
	refresh();
	QObject::connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), refresh);
	QObject::connect(half, &QPushButton::clicked, [=]() { spin->setValue(spin->value() / 2.0); });
	QObject::connect(dbl, &QPushButton::clicked, [=]() { spin->setValue(spin->value() * 2.0); });
	QObject::connect(bars, qOverload<int>(&QComboBox::activated), [=](int) {
		const int b = bars->currentData().toInt();
		if (b > 0) { spin->setValue(std::clamp(60.0 * 4.0 * b / durationSec, 20.0, 400.0)); }
	});

	auto* btns = new QHBoxLayout;
	auto* match = new QPushButton(QObject::tr("Ajustar ao BPM do projeto"));
	auto* keep = new QPushButton(QObject::tr("Manter como está"));
	auto* cancel = new QPushButton(QObject::tr("Cancelar"));
	match->setObjectName("matchBtn");
	keep->setObjectName("keepBtn");
	match->setDefault(true);
	keep->setAutoDefault(false);
	cancel->setAutoDefault(false);
	btns->addWidget(match);
	btns->addWidget(keep);
	btns->addWidget(cancel);
	lay->addLayout(btns);
	QObject::connect(match, &QPushButton::clicked, &dlg, [&]() { dlg.done(1); });
	QObject::connect(keep, &QPushButton::clicked, &dlg, [&]() { dlg.done(2); });
	QObject::connect(cancel, &QPushButton::clicked, &dlg, [&]() { dlg.done(0); });

	const int r = dlg.exec();
	*srcBpm = spin->value();
	return r == 1 ? DropChoice::Match : (r == 2 ? DropChoice::Keep : DropChoice::Cancel);
}

// ------------------------------------------------------------ modelo: faixas e clipes

Track* sampleTrackAt(QWidget* under)
{
	if (QWidget* tv = ancestorInheriting(under, "lmms::gui::TrackView"))
	{
		Track* t = static_cast<TrackView*>(tv)->getTrack();
		if (t && t->type() == Track::Type::Sample) { return t; }
	}
	return nullptr;
}

float snapBars(QWidget* songEditor)
{
	QWidget* win = songEditor;
	while (win && !win->inherits("lmms::gui::SongEditorWindow")) { win = win->parentWidget(); }
	if (win)
	{
		for (ComboBox* cb : win->findChildren<ComboBox*>())
		{
			const QString t = cb->model() ? cb->model()->currentText() : QString();
			if (!t.contains("Bar")) { continue; }
			if (t.startsWith("1/")) { return 1.0f / std::max(1, t.mid(2).section(' ', 0, 0).toInt()); }
			const int n = t.section(' ', 0, 0).toInt();
			if (n > 0) { return float(n); }
		}
	}
	return 0.25f;
}

int tickForDrop(QWidget* songEditor, const QPoint& global, QWidget* under)
{
	QWidget* tcw = ancestorInheriting(under, "lmms::gui::TrackContentWidget");
	if (!tcw)
	{
		for (QWidget* w : songEditor->findChildren<QWidget*>())
		{
			if (w->inherits("lmms::gui::TrackContentWidget") && w->isVisible()) { tcw = w; break; }
		}
	}
	auto* tcv = static_cast<TrackContainerView*>(songEditor);
	const int xRel = tcw ? std::max(0, tcw->mapFromGlobal(global).x()) : 0;
	const double ticks = double(tcv->currentPosition().getTicks()) + double(xRel) / double(tcv->pixelsPerBar()) * TimePos::ticksPerBar();
	const int interval = std::max(1, int(std::lround(TimePos::ticksPerBar() * snapBars(songEditor))));
	return (int(ticks) / interval) * interval;
}

QDomElement clipState(Clip* clip, QDomDocument& doc)
{
	QDomElement holder = doc.createElement("h");
	doc.appendChild(holder);
	clip->saveState(doc, holder);
	return holder.firstChildElement();
}

// Cria um clipe de áudio em `track`, em `ticks`, tocando `path`.
Clip* placeClip(Track* track, int ticks, const QString& path, double durationSec)
{
	track->addJournalCheckPoint();
	Clip* clip = track->createClip(TimePos(ticks));
	if (!clip) { return nullptr; }
	QDomDocument doc;
	QDomElement el = doc.createElement("sampleclip");
	el.setAttribute("pos", ticks);
	el.setAttribute("len", ticksForSeconds(durationSec));
	el.setAttribute("muted", 0);
	el.setAttribute("src", path);
	el.setAttribute("off", 0);
	el.setAttribute("autoresize", 1);
	clip->restoreState(el);
	clip->selectViewOnCreate(true);
	Engine::getSong()->setModified();
	return clip;
}

// Troca o áudio de um clipe existente (mantém posição e demais atributos).
bool swapClipAudio(QWidget* clipView, const QString& newPath, double newDurationSec)
{
	if (!clipView) { return false; }
	Clip* clip = static_cast<ClipView*>(clipView)->getClip();
	if (!clip) { return false; }
	QDomDocument doc;
	QDomElement el = clipState(clip, doc);
	el.setAttribute("src", newPath);
	el.setAttribute("off", 0);
	el.removeAttribute("data");
	el.removeAttribute("reversed");
	if (el.attribute("autoresize", "1") != "0") { el.setAttribute("len", ticksForSeconds(newDurationSec)); }
	clip->getTrack()->addJournalCheckPoint();
	clip->restoreState(el);
	clipView->update();
	Engine::getSong()->setModified();
	return true;
}

// ------------------------------------------------------------ drop

struct DropJob
{
	QPointer<QWidget> songEditor;
	QPoint global;
	QStringList paths;
};

bool g_dropBusy = false;

void processDrop(DropJob job)
{
	if (!job.songEditor) { return; }
	g_dropBusy = true;
	QWidget* parent = mainWindow();
	QWidget* under = QApplication::widgetAt(job.global);
	if (!ancestorInheriting(under, "lmms::gui::SongEditor")) { under = nullptr; }
	Track* firstTrack = sampleTrackAt(under);
	LOG("drop em (%d,%d): widget=%s, faixa de amostra sob o mouse=%d", job.global.x(), job.global.y(), under ? under->metaObject()->className() : "(nenhum)", int(firstTrack != nullptr));
	const int tick0 = tickForDrop(job.songEditor, job.global, under);
	bool first = true;

	for (const QString& path : job.paths)
	{
		fldsp::AudioData audio;
		std::string err;
		QApplication::setOverrideCursor(Qt::WaitCursor);
		const bool readOk = fldsp::readAudio(path.toStdString(), audio, &err);
		fldsp::BpmResult det;
		if (readOk) { det = fldsp::detectBpm(audio); }
		QApplication::restoreOverrideCursor();
		if (!readOk)
		{
			QMessageBox::warning(parent, QObject::tr("Áudio"), QObject::tr("Não foi possível abrir %1:\n%2").arg(path, QString::fromStdString(err)));
			continue;
		}

		QString finalPath = path;
		double finalDur = audio.durationSec();
		const double proj = projectBpm();
		LOG("detectado %.2f BPM (rítmo %.2f, g %.2f) em %s; projeto %.0f", det.bpm, det.rhythmCv, det.gridScore, qPrintable(path), proj);

		if (det.bpm > 0.0 && std::fabs(det.bpm / proj - 1.0) > 0.003)
		{
			double srcBpm = det.bpm;
			const DropChoice c = askDropChoice(parent, QFileInfo(path).fileName(), audio.durationSec(), det, proj, &srcBpm);
			if (c == DropChoice::Cancel) { continue; }
			if (c == DropChoice::Match)
			{
				EditSettings e;
				e.srcBpm = srcBpm;
				e.targetBpm = proj;
				e.tempoMode = 1;
				e.proc.timeRatio = srcBpm / proj;
				const QString out = outputPathFor(path, e);
				if (!QFileInfo::exists(out))
				{
					fldsp::AudioData res;
					QString perr;
					if (!runProcess(parent, QObject::tr("Ajustando %1 de %2 para %3 BPM...").arg(QFileInfo(path).fileName()).arg(srcBpm, 0, 'f', 1).arg(proj, 0, 'f', 0),
							audio, e.proc, res, &perr))
					{
						if (perr != "cancelado") { QMessageBox::warning(parent, QObject::tr("Áudio"), perr); }
						continue;
					}
					std::string werr;
					if (!fldsp::writeWavFloat(out.toStdString(), res, &werr))
					{
						QMessageBox::warning(parent, QObject::tr("Áudio"), QString::fromStdString(werr));
						continue;
					}
					finalDur = res.durationSec();
				}
				else
				{
					finalDur = audio.durationSec() * e.proc.timeRatio;
				}
				writeSidecar(out, path, e);
				finalPath = out;
			}
			else
			{
				// guarda o BPM estimado para o editor (sem renderizar nada)
			}
		}

		// onde colocar: faixa de amostra sob o mouse (só o 1º arquivo), senão faixa nova
		Track* tr = first ? firstTrack : nullptr;
		if (!tr)
		{
			tr = Track::create(Track::Type::Sample, Engine::getSong());
			tr->setName(QFileInfo(path).completeBaseName());
		}
		if (Clip* clip = placeClip(tr, tick0, finalPath, finalDur)) { LOG("clipe criado em %d (%s)", tick0, qPrintable(finalPath)); (void)clip; }
		first = false;
	}
	g_dropBusy = false;
}

// ------------------------------------------------------------ editor de clipe de áudio

class ClipEditor : public QDialog
{
public:
	ClipEditor(QWidget* clipView, QWidget* parent) : QDialog(parent), m_view(clipView)
	{
		setObjectName("flstyleClipEditor");
		setAttribute(Qt::WA_DeleteOnClose);
		setWindowTitle(tr("Clipe de áudio"));
		build();
		load();
	}

	bool ok() const { return m_ok; }

	// usado pelos testes
	bool applyNow() { return apply(); }

private:
	QPointer<QWidget> m_view;
	bool m_ok = false;
	QString m_original;          // arquivo original (nunca alterado)
	fldsp::AudioData m_audio;    // original decodificado
	double m_srcBpm = 0.0;
	QLabel* m_title = nullptr;
	QDoubleSpinBox *m_bpm = nullptr, *m_target = nullptr, *m_gain = nullptr, *m_fadeIn = nullptr, *m_fadeOut = nullptr;
	QComboBox *m_mode = nullptr, *m_bars = nullptr;
	QSpinBox *m_semi = nullptr, *m_cents = nullptr;
	QCheckBox *m_norm = nullptr, *m_rev = nullptr;
	QLabel *m_ratioLbl = nullptr, *m_pitchLbl = nullptr;
	QPushButton *m_apply = nullptr, *m_restore = nullptr;

	Clip* clip() const { return m_view ? static_cast<ClipView*>(m_view.data())->getClip() : nullptr; }

	void build()
	{
		auto* lay = new QVBoxLayout(this);
		m_title = new QLabel;
		m_title->setWordWrap(true);
		lay->addWidget(m_title);

		// --- andamento
		auto* gb1 = new QGroupBox(tr("Andamento (BPM)"));
		auto* f1 = new QFormLayout(gb1);
		m_bpm = new QDoubleSpinBox;
		m_bpm->setObjectName("srcBpm");
		m_bpm->setRange(20.0, 400.0);
		m_bpm->setDecimals(2);
		m_bpm->setSingleStep(0.5);
		auto* half = new QPushButton("÷2");
		auto* dbl = new QPushButton("×2");
		auto* detect = new QPushButton(tr("Detectar"));
		half->setFixedWidth(40);
		dbl->setFixedWidth(40);
		for (QPushButton* b : {half, dbl, detect}) { b->setAutoDefault(false); }
		auto* r1 = new QHBoxLayout;
		r1->addWidget(m_bpm, 1);
		r1->addWidget(half);
		r1->addWidget(dbl);
		r1->addWidget(detect);
		f1->addRow(tr("BPM do arquivo:"), r1);
		m_bars = new QComboBox;
		m_bars->addItem(tr("(informar BPM)"), 0);
		for (int b : {1, 2, 4, 8, 16, 32}) { m_bars->addItem(tr("%1 compasso(s)").arg(b), b); }
		f1->addRow(tr("O arquivo tem:"), m_bars);
		m_mode = new QComboBox;
		m_mode->setObjectName("tempoMode");
		m_mode->addItem(tr("Manter como está"));
		m_mode->addItem(tr("Ajustar ao BPM do projeto"));
		m_mode->addItem(tr("BPM personalizado"));
		f1->addRow(tr("Tempo:"), m_mode);
		m_target = new QDoubleSpinBox;
		m_target->setObjectName("targetBpm");
		m_target->setRange(20.0, 400.0);
		m_target->setDecimals(2);
		m_target->setSingleStep(0.5);
		f1->addRow(tr("BPM de destino:"), m_target);
		m_ratioLbl = new QLabel;
		f1->addRow(tr("Duração resultante:"), m_ratioLbl);
		lay->addWidget(gb1);

		// --- tom
		auto* gb2 = new QGroupBox(tr("Tom (pitch) - mantém a duração"));
		auto* f2 = new QFormLayout(gb2);
		m_semi = new QSpinBox;
		m_semi->setObjectName("semitones");
		m_semi->setRange(-24, 24);
		m_semi->setSuffix(tr(" semitons"));
		m_cents = new QSpinBox;
		m_cents->setObjectName("cents");
		m_cents->setRange(-100, 100);
		m_cents->setSuffix(tr(" cents"));
		auto* r2 = new QHBoxLayout;
		r2->addWidget(m_semi);
		r2->addWidget(m_cents);
		f2->addRow(tr("Transposição:"), r2);
		m_pitchLbl = new QLabel;
		f2->addRow(tr("Total:"), m_pitchLbl);
		lay->addWidget(gb2);

		// --- áudio
		auto* gb3 = new QGroupBox(tr("Áudio"));
		auto* f3 = new QFormLayout(gb3);
		m_gain = new QDoubleSpinBox;
		m_gain->setObjectName("gainDb");
		m_gain->setRange(-36.0, 24.0);
		m_gain->setSuffix(" dB");
		m_gain->setSingleStep(0.5);
		f3->addRow(tr("Ganho:"), m_gain);
		m_norm = new QCheckBox(tr("Normalizar (pico em -1 dBFS)"));
		m_rev = new QCheckBox(tr("Reverter"));
		m_rev->setObjectName("reverse");
		f3->addRow(m_norm);
		f3->addRow(m_rev);
		m_fadeIn = new QDoubleSpinBox;
		m_fadeIn->setObjectName("fadeIn");
		m_fadeIn->setRange(0.0, 10000.0);
		m_fadeIn->setSuffix(" ms");
		m_fadeOut = new QDoubleSpinBox;
		m_fadeOut->setObjectName("fadeOut");
		m_fadeOut->setRange(0.0, 10000.0);
		m_fadeOut->setSuffix(" ms");
		f3->addRow(tr("Fade in:"), m_fadeIn);
		f3->addRow(tr("Fade out:"), m_fadeOut);
		lay->addWidget(gb3);

		auto* note = new QLabel(tr("<small>Os ajustes geram uma cópia processada do áudio (o arquivo original não é alterado). "
								   "Ouça tocando o projeto depois de aplicar.</small>"));
		note->setWordWrap(true);
		lay->addWidget(note);

		auto* btns = new QHBoxLayout;
		m_apply = new QPushButton(tr("Aplicar"));
		m_apply->setObjectName("applyBtn");
		m_restore = new QPushButton(tr("Restaurar original"));
		m_restore->setObjectName("restoreBtn");
		auto* close = new QPushButton(tr("Fechar"));
		m_apply->setDefault(true);
		m_restore->setAutoDefault(false);
		close->setAutoDefault(false);
		setMinimumWidth(460);
		btns->addWidget(m_apply);
		btns->addWidget(m_restore);
		btns->addStretch(1);
		btns->addWidget(close);
		lay->addLayout(btns);

		connect(m_bpm, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) { refreshLabels(); });
		connect(m_target, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) { refreshLabels(); });
		connect(m_mode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { refreshLabels(); });
		connect(m_semi, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) { refreshLabels(); });
		connect(m_cents, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) { refreshLabels(); });
		connect(half, &QPushButton::clicked, this, [this]() { m_bpm->setValue(m_bpm->value() / 2.0); });
		connect(dbl, &QPushButton::clicked, this, [this]() { m_bpm->setValue(m_bpm->value() * 2.0); });
		connect(m_bars, qOverload<int>(&QComboBox::activated), this, [this](int) {
			const int b = m_bars->currentData().toInt();
			if (b > 0 && m_audio.durationSec() > 0) { m_bpm->setValue(std::clamp(240.0 * b / m_audio.durationSec(), 20.0, 400.0)); }
		});
		connect(detect, &QPushButton::clicked, this, [this]() {
			QApplication::setOverrideCursor(Qt::WaitCursor);
			const fldsp::BpmResult r = fldsp::detectBpm(m_audio);
			QApplication::restoreOverrideCursor();
			if (r.bpm > 0) { m_bpm->setValue(r.bpm); }
			else { QMessageBox::information(this, tr("Detectar BPM"), tr("Não encontrei um andamento claro neste áudio. Informe o BPM manualmente.")); }
		});
		connect(m_apply, &QPushButton::clicked, this, [this]() { apply(); });
		connect(m_restore, &QPushButton::clicked, this, [this]() { restore(); });
		connect(close, &QPushButton::clicked, this, &QDialog::close);
	}

	double targetBpm() const
	{
		switch (m_mode->currentIndex())
		{
		case 1: return projectBpm();
		case 2: return m_target->value();
		default: return 0.0;
		}
	}

	double timeRatio() const
	{
		const double t = targetBpm();
		return t > 0.0 ? m_bpm->value() / t : 1.0;
	}

	void refreshLabels()
	{
		m_target->setEnabled(m_mode->currentIndex() == 2);
		if (m_mode->currentIndex() == 1) { m_target->setValue(projectBpm()); }
		const double dur = m_audio.durationSec() * timeRatio();
		m_ratioLbl->setText(tr("%1 s (%2% do original)").arg(dur, 0, 'f', 2).arg(timeRatio() * 100.0, 0, 'f', 1));
		const double st = m_semi->value() + m_cents->value() / 100.0;
		m_pitchLbl->setText(tr("%1 semitons").arg(st, 0, 'f', 2));
	}

	void load()
	{
		Clip* c = clip();
		if (!c) { return; }
		QDomDocument doc;
		const QDomElement el = clipState(c, doc);
		const QString src = el.attribute("src");
		if (src.isEmpty())
		{
			QMessageBox::information(this, tr("Clipe de áudio"), tr("Este clipe usa áudio embutido no projeto e não pode ser editado aqui."));
			return;
		}
		const QString abs = PathUtil::toAbsolute(src);
		EditSettings es;
		QString original = abs;
		const bool ours = readSidecar(abs, &original, &es);
		if (ours && !QFileInfo::exists(original)) { original = abs; }

		std::string err;
		QApplication::setOverrideCursor(Qt::WaitCursor);
		const bool rd = fldsp::readAudio(original.toStdString(), m_audio, &err);
		double bpm = ours ? es.srcBpm : 0.0;
		if (rd && bpm <= 0.0) { bpm = fldsp::detectBpm(m_audio).bpm; }
		QApplication::restoreOverrideCursor();
		if (!rd)
		{
			QMessageBox::warning(this, tr("Clipe de áudio"), tr("Não foi possível abrir %1:\n%2").arg(original, QString::fromStdString(err)));
			return;
		}
		m_original = original;
		m_ok = true;
		m_title->setText(tr("<b>%1</b><br>%2 Hz, %3 canal(is), %4 s - projeto: %5 BPM")
			.arg(QFileInfo(original).fileName().toHtmlEscaped()).arg(m_audio.sampleRate).arg(m_audio.channels)
			.arg(m_audio.durationSec(), 0, 'f', 2).arg(projectBpm(), 0, 'f', 0));
		m_bpm->setValue(bpm > 0 ? bpm : projectBpm());
		if (ours)
		{
			m_mode->setCurrentIndex(es.tempoMode);
			m_target->setValue(es.targetBpm > 0 ? es.targetBpm : projectBpm());
			m_semi->setValue(es.semitones);
			m_cents->setValue(es.cents);
			m_gain->setValue(es.proc.gainDb);
			m_norm->setChecked(es.proc.normalize);
			m_rev->setChecked(es.proc.reverse);
			m_fadeIn->setValue(es.proc.fadeInMs);
			m_fadeOut->setValue(es.proc.fadeOutMs);
		}
		else { m_target->setValue(projectBpm()); }
		refreshLabels();
	}

	bool apply()
	{
		if (!m_ok || !m_view) { return false; }
		EditSettings e;
		e.srcBpm = m_bpm->value();
		e.targetBpm = targetBpm();
		e.tempoMode = m_mode->currentIndex();
		e.semitones = m_semi->value();
		e.cents = m_cents->value();
		e.proc.timeRatio = timeRatio();
		e.proc.semitones = e.semitones + e.cents / 100.0;
		e.proc.gainDb = m_gain->value();
		e.proc.normalize = m_norm->isChecked();
		e.proc.reverse = m_rev->isChecked();
		e.proc.fadeInMs = m_fadeIn->value();
		e.proc.fadeOutMs = m_fadeOut->value();

		if (e.proc.isNeutral()) { return restore(); }

		const QString out = outputPathFor(m_original, e);
		double dur = m_audio.durationSec() * e.proc.timeRatio;
		if (!QFileInfo::exists(out))
		{
			fldsp::AudioData res;
			QString err;
			if (!runProcess(this, tr("Processando %1...").arg(QFileInfo(m_original).fileName()), m_audio, e.proc, res, &err))
			{
				if (err != "cancelado") { QMessageBox::warning(this, tr("Clipe de áudio"), err); }
				return false;
			}
			std::string werr;
			if (!fldsp::writeWavFloat(out.toStdString(), res, &werr))
			{
				QMessageBox::warning(this, tr("Clipe de áudio"), QString::fromStdString(werr));
				return false;
			}
			dur = res.durationSec();
		}
		writeSidecar(out, m_original, e);
		LOG("aplicado: %s (%.2fs)", qPrintable(out), dur);
		return swapClipAudio(m_view, out, dur);
	}

	bool restore()
	{
		if (!m_ok || !m_view) { return false; }
		m_mode->setCurrentIndex(0);
		m_semi->setValue(0);
		m_cents->setValue(0);
		m_gain->setValue(0);
		m_norm->setChecked(false);
		m_rev->setChecked(false);
		m_fadeIn->setValue(0);
		m_fadeOut->setValue(0);
		return swapClipAudio(m_view, m_original, m_audio.durationSec());
	}
};

} // namespace

// ============================================================ API para flstyle.cpp

// Devolve true se o evento foi tratado (e deve ser consumido).
bool flaudioHandleEvent(QObject* watched, QEvent* ev)
{
	auto* w = qobject_cast<QWidget*>(watched);
	if (!w) { return false; }

	switch (ev->type())
	{
	case QEvent::DragEnter:
	case QEvent::DragMove:
	{
		auto* de = static_cast<QDragMoveEvent*>(ev);
		const bool inPatternEditor = ancestorInheriting(w, "lmms::gui::PatternEditorWindow") != nullptr;
		const bool inSongEditor = ancestorInheriting(w, "lmms::gui::SongEditor") != nullptr;
		if (!inPatternEditor && !inSongEditor) { return false; }
		if (audioPathsFromMime(de->mimeData()).isEmpty()) { return false; }
		de->acceptProposedAction();
		return true;
	}
	case QEvent::Drop:
	{
		auto* de = static_cast<QDropEvent*>(ev);
		if (ancestorInheriting(w, "lmms::gui::PatternEditorWindow"))
		{
			const QStringList paths = audioPathsFromMime(de->mimeData());
			if (paths.isEmpty()) { return false; }
			de->acceptProposedAction();
			QTimer::singleShot(0, [paths]() { flpatternDropFiles(paths); });
			return true;
		}
		QWidget* se = ancestorInheriting(w, "lmms::gui::SongEditor");
		if (!se) { return false; }
		const QStringList paths = audioPathsFromMime(de->mimeData());
		if (paths.isEmpty()) { return false; }
		DropJob job{QPointer<QWidget>(se), w->mapToGlobal(de->pos()), paths};
		de->acceptProposedAction();
		// fora do tratador do drop, para os diálogos não travarem a origem do arrasto
		QTimer::singleShot(0, [job]() { processDrop(job); });
		return true;
	}
	case QEvent::MouseButtonDblClick:
	{
		auto* me = static_cast<QMouseEvent*>(ev);
		if (me->button() != Qt::LeftButton) { return false; }
		QWidget* cvw = ancestorInheriting(w, "lmms::gui::SampleClipView");
		if (!cvw) { return false; }
		Clip* clip = static_cast<ClipView*>(cvw)->getClip();
		if (!clip || !clip->getTrack() || clip->getTrack()->type() != Track::Type::Sample) { return false; }
		QPointer<QWidget> guard(cvw);
		QTimer::singleShot(0, [guard]() {
			if (!guard) { return; }
			auto* dlg = new ClipEditor(guard, mainWindow());
			if (!dlg->ok()) { dlg->close(); return; }
			dlg->show();
		});
		return true;
	}
	default: return false;
	}
}

// ============================================================ autoteste (LMMS_FLSTYLE_SELFTEST)

namespace
{

void writeTestLoop(const QString& path, double bpm, double sec)
{
	fldsp::AudioData a;
	a.sampleRate = 44100;
	a.channels = 2;
	const size_t n = size_t(sec * a.sampleRate);
	a.samples.assign(n * 2, 0.f);
	const double beat = 60.0 / bpm;
	unsigned rng = 12345;
	auto noise = [&]() { rng = rng * 1664525u + 1013904223u; return float((rng >> 8) & 0xFFFF) / 32768.f - 1.f; };
	int idx = 0;
	for (double t = 0; t < sec; t += beat / 2.0, ++idx)
	{
		const size_t s0 = size_t(t * a.sampleRate);
		const bool on = idx % 2 == 0;
		const int bn = idx / 2;
		auto put = [&](size_t i, float v) { if (i < n) { a.samples[i * 2] += v; a.samples[i * 2 + 1] += v; } };
		if (on && (bn % 4 == 0 || bn % 4 == 2)) { for (size_t k = 0; k < 7000; ++k) { const double x = double(k) / a.sampleRate; put(s0 + k, float(0.9 * std::sin(2 * M_PI * (50 * x + 60 * (1 - std::exp(-30 * x)) / 30)) * std::exp(-18 * x))); } }
		if (on && (bn % 4 == 1 || bn % 4 == 3)) { for (size_t k = 0; k < 6000; ++k) { const double x = double(k) / a.sampleRate; put(s0 + k, float(0.6 * noise() * std::exp(-25 * x))); } }
		for (size_t k = 0; k < 1800; ++k) { const double x = double(k) / a.sampleRate; put(s0 + k, float(0.25 * noise() * std::exp(-90 * x))); }
	}
	fldsp::writeWavFloat(path.toStdString(), a);
}

void pump(int ms)
{
	QEventLoop l;
	QTimer::singleShot(ms, &l, &QEventLoop::quit);
	l.exec();
}

bool waitFor(const std::function<bool()>& cond, int timeoutMs)
{
	for (int t = 0; t < timeoutMs; t += 50)
	{
		if (cond()) { return true; }
		pump(50);
	}
	return cond();
}

int sampleTrackCount()
{
	int n = 0;
	for (Track* t : Engine::getSong()->tracks()) { n += t->type() == Track::Type::Sample; }
	return n;
}

QString clipSrc(Clip* c)
{
	QDomDocument d;
	return PathUtil::toAbsolute(clipState(c, d).attribute("src"));
}

int clipLen(Clip* c)
{
	QDomDocument d;
	return clipState(c, d).attribute("len").toInt();
}

QWidget* findSongEditor()
{
	for (QWidget* w : qApp->allWidgets()) { if (std::strcmp(w->metaObject()->className(), "lmms::gui::SongEditor") == 0) { return w; } }
	return nullptr;
}

QPoint rowPoint(QWidget* se, Track* wanted, Track::Type type, int dx)
{
	for (QWidget* w : se->findChildren<QWidget*>())
	{
		if (!w->inherits("lmms::gui::TrackView") || !w->isVisible()) { continue; }
		Track* t = static_cast<TrackView*>(w)->getTrack();
		if (wanted ? t != wanted : t->type() != type) { continue; }
		for (QScrollArea* sa : se->findChildren<QScrollArea*>()) { if (sa->isAncestorOf(w)) { sa->ensureWidgetVisible(w, 0, 0); pump(300); } }
		QWidget* tcw = nullptr;
		for (QWidget* c : w->findChildren<QWidget*>()) { if (c->inherits("lmms::gui::TrackContentWidget")) { tcw = c; break; } }
		if (tcw) { return tcw->mapToGlobal(QPoint(dx, tcw->height() / 2)); }
	}
	return QPoint(-1, -1);
}

void sendDrop(QWidget* se, const QPoint& global, const QString& file)
{
	QMimeData md;
	md.setUrls({QUrl::fromLocalFile(file)});
	const QPoint local = se->mapFromGlobal(global);
	QDragEnterEvent enter(local, Qt::CopyAction, &md, Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(se, &enter);
	QDropEvent drop(QPointF(local), Qt::CopyAction, &md, Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(se, &drop);
	std::fprintf(stderr, "[flaudio-test] drop enviado (enter aceito=%d)\n", int(enter.isAccepted()));
}

} // namespace

void flaudioSelfTest()
{
	qputenv("LMMS_FLSTYLE_CLIPDROP", "1");
	QWidget* se = findSongEditor();
	if (!se) { std::fprintf(stderr, "[flaudio-test] SongEditor não encontrado\n"); return; }
	// o teste de notas deixa o Piano Roll aberto por cima do Song Editor: fecha
	for (QWidget* w : qApp->allWidgets()) { if (w->inherits("lmms::gui::PianoRollWindow") && w->parentWidget()) { w->parentWidget()->hide(); } }
	pump(300);
	const QString wav = "/tmp/flstyle_loop_128.wav";
	writeTestLoop(wav, 128.0, 60.0 / 128.0 * 16.0);   // 4 compassos a 128 BPM = 7,5 s
	const double proj = projectBpm();
	std::fprintf(stderr, "[flaudio-test] projeto %.0f BPM; arquivo de teste: 128 BPM, 7.50 s\n", proj);

	if (qEnvironmentVariableIsSet("LMMS_FLSTYLE_DNDTEST"))
	{
		// arrasto REAL (QDrag + mouse físico via xdotool): testa a aceitação do drop pelos widgets do LMMS
		qputenv("LMMS_FLSTYLE_AUTO", "match");
		const int t0 = int(Engine::getSong()->tracks().size());
		auto* drag = new QDrag(se);
		auto* md = new QMimeData;
		md->setUrls({QUrl::fromLocalFile(wav)});
		drag->setMimeData(md);
		std::fprintf(stderr, "[flaudio-test] DND: iniciando QDrag real (mova o mouse e solte)\n");
		const Qt::DropAction r = drag->exec(Qt::CopyAction);
		std::fprintf(stderr, "[flaudio-test] DND: QDrag terminou com ação=%d (1=copiar, 0=recusado)\n", int(r));
		waitFor([&]() { return !g_dropBusy && int(Engine::getSong()->tracks().size()) > t0; }, 60000);
		std::fprintf(stderr, "[flaudio-test] DND: faixas %d -> %zu; faixas de amostra: %d\n", t0, Engine::getSong()->tracks().size(), sampleTrackCount());
		return;
	}
	if (qEnvironmentVariableIsSet("LMMS_FLSTYLE_DROPONLY"))
	{
		sendDrop(se, rowPoint(se, nullptr, Track::Type::Instrument, 300), wav);
		return;
	}

	qputenv("LMMS_FLSTYLE_AUTO", "match");
	const int tracks0 = int(Engine::getSong()->tracks().size()), samp0 = sampleTrackCount();
	sendDrop(se, rowPoint(se, nullptr, Track::Type::Instrument, 300), wav);
	const bool done1 = waitFor([&]() { return !g_dropBusy && sampleTrackCount() == samp0 + 1; }, 90000);
	Track* nt = nullptr;
	for (Track* t : Engine::getSong()->tracks()) { if (t->type() == Track::Type::Sample) { nt = t; } }
	std::fprintf(stderr, "[flaudio-test] 1) soltar sobre faixa de INSTRUMENTO: concluiu=%d; faixas %d -> %zu; faixas de amostra %d -> %d (esperado +1)\n",
		int(done1), tracks0, Engine::getSong()->tracks().size(), samp0, sampleTrackCount());
	if (!nt || nt->numOfClips() != 1) { std::fprintf(stderr, "[flaudio-test] FALHA: faixa nova sem 1 clipe\n"); return; }
	Clip* c1 = nt->getClip(0);
	fldsp::AudioData res;
	fldsp::readAudio(clipSrc(c1).toStdString(), res);
	const double expectDur = 7.5 * 128.0 / proj;
	std::fprintf(stderr, "[flaudio-test]    clipe em %d ticks, len %d ticks (esperado ~%d); src=%s\n", c1->startPosition().getTicks(), clipLen(c1),
		ticksForSeconds(expectDur), qPrintable(QFileInfo(clipSrc(c1)).fileName()));
	std::fprintf(stderr, "[flaudio-test]    duração do arquivo esticado %.3f s (esperado %.3f s); nome da faixa '%s'\n", res.durationSec(), expectDur, qPrintable(nt->name()));

	// 2) soltar sobre a faixa de amostra criada: deve ir para a MESMA faixa (rola até ela antes)
	for (QScrollArea* sa : se->findChildren<QScrollArea*>()) { sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum()); }
	pump(500);
	qputenv("LMMS_FLSTYLE_AUTO", "keep");
	const int tracks1 = int(Engine::getSong()->tracks().size());
	const QPoint p2 = rowPoint(se, nt, Track::Type::Sample, 160);
	std::fprintf(stderr, "[flaudio-test]    ponto do drop 2: (%d,%d)\n", p2.x(), p2.y());
	if (mainWindow()) { mainWindow()->grab().save("/tmp/flstyle_before_drop2.png"); }
	sendDrop(se, p2, wav);
	waitFor([&]() { return !g_dropBusy && nt->numOfClips() == 2; }, 20000);
	std::fprintf(stderr, "[flaudio-test] 2) soltar sobre a faixa de amostra: clipes na faixa %d (esperado 2); nº de faixas %d -> %zu (esperado igual); %s\n",
		nt->numOfClips(), tracks1, Engine::getSong()->tracks().size(), nt->numOfClips() == 2 ? qPrintable(QFileInfo(clipSrc(nt->getClip(1))).fileName()) : "?");

	// 3) editor: clique duplo no 1º clipe, +2 semitons, +3 dB
	QWidget* view = nullptr;
	for (QWidget* w : se->findChildren<QWidget*>()) { if (w->inherits("lmms::gui::SampleClipView") && static_cast<ClipView*>(w)->getClip() == c1) { view = w; } }
	if (!view) { std::fprintf(stderr, "[flaudio-test] FALHA: vista do clipe não encontrada\n"); return; }
	QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(5, 5), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(view, &dbl);
	QDialog* dlg = nullptr;
	waitFor([&]() { dlg = mainWindow() ? mainWindow()->findChild<QDialog*>("flstyleClipEditor") : nullptr; return dlg != nullptr; }, 15000);
	if (!dlg) { std::fprintf(stderr, "[flaudio-test] FALHA: editor não abriu\n"); return; }
	pump(300);
	dlg->grab().save("/tmp/flstyle_editor.png");
	std::fprintf(stderr, "[flaudio-test] 3) editor aberto: BPM do arquivo mostrado = %.2f, modo de tempo = %d (1 = projeto)\n",
		dlg->findChild<QDoubleSpinBox*>("srcBpm")->value(), dlg->findChild<QComboBox*>("tempoMode")->currentIndex());
	dlg->findChild<QSpinBox*>("semitones")->setValue(2);
	dlg->findChild<QDoubleSpinBox*>("gainDb")->setValue(3.0);
	const QString before = clipSrc(c1);
	dlg->findChild<QPushButton*>("applyBtn")->click();
	waitFor([&]() { return clipSrc(c1) != before; }, 90000);
	fldsp::AudioData r2;
	fldsp::readAudio(clipSrc(c1).toStdString(), r2);
	QString orig; EditSettings es;
	const bool side = readSidecar(clipSrc(c1), &orig, &es);
	std::fprintf(stderr, "[flaudio-test]    após Aplicar: src=%s duração %.3f s (esperado %.3f s) len=%d ticks; sidecar=%d (pitch %.2f st, ganho %.1f dB, original=%s)\n",
		qPrintable(QFileInfo(clipSrc(c1)).fileName()), r2.durationSec(), expectDur, clipLen(c1), int(side), es.proc.semitones, es.proc.gainDb, qPrintable(QFileInfo(orig).fileName()));

	// 4) restaurar
	dlg->findChild<QPushButton*>("restoreBtn")->click();
	pump(500);
	std::fprintf(stderr, "[flaudio-test] 4) após Restaurar: src=%s (esperado o original do teste), len=%d ticks (esperado ~%d)\n",
		qPrintable(clipSrc(c1)), clipLen(c1), ticksForSeconds(7.5));
	dlg->close();
	std::fprintf(stderr, "[flaudio-test] FIM\n");
}
