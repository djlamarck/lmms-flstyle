// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * flrack.cpp - Pattern Editor (sequencer nativo), transporte e gravação
 * vocal estilo FL Studio (parte do módulo libflstyle.so; ver flstyle.cpp).
 *
 *  - Soltar arquivos de áudio no Pattern Editor nativo cria canais
 *    (InstrumentTrack + AudioFileProcessor dentro do PatternStore do LMMS) no
 *    padrão atual, com clipes de passos (grade de 16 passos) do próprio LMMS.
 *  - Barra de transporte compacta (PAT/SONG, Stop, Play, Record, ARM, MON)
 *    integrada ao topo da janela principal, com as cores do tema do LMMS, e
 *    painel de gravação vocal com medidor de nível.
 *  - A gravação vocal captura o microfone padrão via PulseAudio/PipeWire
 *    (libpulse-simple carregada dinamicamente), salva um WAV e cria uma
 *    SampleTrack com SampleClip no Song Editor na posição do playhead.
 */
#include "flrack.h"
#include "fldsp.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDomDocument>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <functional>
#include <QCloseEvent>
#include <QKeySequence>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QMessageBox>
#include <QMetaObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QShortcut>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <thread>
#include <vector>

#include <pulse/error.h>
#include <pulse/sample.h>
#include <pulse/simple.h>

#include "AudioEngine.h"
#include "Clip.h"
#include "Engine.h"
#include "embed.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "Note.h"
#include "PathUtil.h"
#include "PatternClip.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "Song.h"
#include "TimePos.h"
#include "Track.h"
#include "TrackContainer.h"

using namespace lmms;

namespace
{

bool debugOn()
{
	static const bool d = qEnvironmentVariableIsSet("LMMS_FLSTYLE_DEBUG");
	return d;
}
#define LOG(...) do { if (debugOn()) { std::fprintf(stderr, "[flrack] " __VA_ARGS__); std::fputc('\n', stderr); } } while (0)

PatternStore* ps() { return Engine::patternStore(); }

QWidget* mainWindowWidget()
{
	for (QWidget* w : QApplication::topLevelWidgets())
	{
		if (w->inherits("lmms::gui::MainWindow")) { return w; }
	}
	return nullptr;
}

QString sanitizeChannelName(const QString& path)
{
	QString n = PathUtil::cleanName(QFileInfo(path).completeBaseName()).trimmed();
	if (n.isEmpty()) { n = QStringLiteral("Sample"); }
	return n;
}

QString recordingsDir()
{
	const QString base = QDir::cleanPath(PathUtil::baseLocation(PathUtil::Base::UserSample));
	const QString dir = base + "/FL-style/recordings";
	QDir().mkpath(dir);
	return dir;
}

// ---------------------------------------------------------------- PulseAudio

struct PulseApi
{
	void* lib = nullptr;
	pa_simple* (*newStream)(const char*, const char*, pa_stream_direction_t, const char*, const char*,
		const pa_sample_spec*, const pa_channel_map*, const pa_buffer_attr*, int*) = nullptr;
	int (*readStream)(pa_simple*, void*, size_t, int*) = nullptr;
	int (*writeStream)(pa_simple*, const void*, size_t, int*) = nullptr;
	void (*freeStream)(pa_simple*) = nullptr;
	bool loaded = false;
};

PulseApi& pulseApi()
{
	static PulseApi api;
	static bool tried = false;
	if (tried) { return api; }
	tried = true;

	QStringList candidates;
	QString exe = QFile::symLinkTarget(QStringLiteral("/proc/self/exe"));
	if (exe.isEmpty()) { exe = QCoreApplication::applicationFilePath(); }
	if (!exe.isEmpty())
	{
		const QString appDir = QFileInfo(exe).absolutePath(); // .../usr/bin
		candidates << appDir + "/../lib/libpulse-simple.so.0";
	}
	candidates << QStringLiteral("libpulse-simple.so.0")
		<< QStringLiteral("/usr/lib/x86_64-linux-gnu/libpulse-simple.so.0")
		<< QStringLiteral("/usr/lib64/libpulse-simple.so.0")
		<< QStringLiteral("/usr/lib/libpulse-simple.so.0");

	for (const QString& c : candidates)
	{
		void* h = dlopen(c.toLocal8Bit().constData(), RTLD_NOW | RTLD_LOCAL);
		if (!h) { continue; }
		auto n = reinterpret_cast<decltype(api.newStream)>(dlsym(h, "pa_simple_new"));
		auto r = reinterpret_cast<decltype(api.readStream)>(dlsym(h, "pa_simple_read"));
		auto w = reinterpret_cast<decltype(api.writeStream)>(dlsym(h, "pa_simple_write"));
		auto f = reinterpret_cast<decltype(api.freeStream)>(dlsym(h, "pa_simple_free"));
		if (n && r && w && f)
		{
			api.lib = h;
			api.newStream = n;
			api.readStream = r;
			api.writeStream = w;
			api.freeStream = f;
			api.loaded = true;
			LOG("PulseAudio simples carregado de %s", qPrintable(c));
			return api;
		}
		dlclose(h);
	}
	LOG("não foi possível carregar libpulse-simple.so.0");
	return api;
}

// Captura (e opcionalmente monitora) o microfone padrão via PulseAudio.
class VocalRecorder
{
public:
	enum class Mode { Idle, Monitoring, Recording };

	~VocalRecorder() { stop(); }

	Mode mode() const { return m_mode; }
	bool isRecording() const { return m_mode == Mode::Recording; }
	bool isMonitoring() const { return m_mode == Mode::Monitoring; }
	bool isIdle() const { return m_mode == Mode::Idle; }
	uint64_t recordedFrames() const { return m_frames.load(); }
	float consumePeak() { return m_peak.exchange(0.f); }
	QString lastError() const { return m_error; }

	bool start(bool record, bool monitor, QString* err = nullptr)
	{
		if (m_mode != Mode::Idle) { stop(); }
		PulseApi& api = pulseApi();
		if (!api.loaded)
		{
			if (err) { *err = QStringLiteral("libpulse-simple.so.0 não encontrada"); }
			return false;
		}
		pa_sample_spec ss;
		ss.format = PA_SAMPLE_FLOAT32LE;
		ss.rate = 44100;
		ss.channels = 1;
		int e = 0;
		pa_simple* rec = api.newStream(nullptr, "LMMS FL Studio", PA_STREAM_RECORD, nullptr,
			record ? "Vocal recording" : "Vocal monitor", &ss, nullptr, nullptr, &e);
		if (!rec)
		{
			const QString msg = QStringLiteral("Não foi possível abrir o microfone (PulseAudio): %1")
				.arg(QString::fromUtf8(pa_strerror(e)));
			if (err) { *err = msg; }
			m_error = msg;
			return false;
		}
		pa_simple* play = nullptr;
		if (monitor)
		{
			play = api.newStream(nullptr, "LMMS FL Studio", PA_STREAM_PLAYBACK, nullptr,
				"Vocal monitor", &ss, nullptr, nullptr, &e);
			if (!play)
			{
				api.freeStream(rec);
				const QString msg = QStringLiteral("Não foi possível abrir a saída para monitoração: %1")
					.arg(QString::fromUtf8(pa_strerror(e)));
				if (err) { *err = msg; }
				m_error = msg;
				return false;
			}
		}

		m_rec = rec;
		m_play = play;
		m_error.clear();
		m_samples.clear();
		m_frames.store(0);
		m_peak.store(0.f);
		m_stop.store(false);
		m_mode = record ? Mode::Recording : Mode::Monitoring;
		m_worker = std::thread([this, rec, play, record]() { workerLoop(rec, play, record); });
		return true;
	}

	void stop()
	{
		m_stop.store(true);
		if (m_worker.joinable()) { m_worker.join(); }
		PulseApi& api = pulseApi();
		if (api.loaded)
		{
			if (m_rec) { api.freeStream(m_rec); m_rec = nullptr; }
			if (m_play) { api.freeStream(m_play); m_play = nullptr; }
		}
		m_rec = nullptr;
		m_play = nullptr;
		m_mode = Mode::Idle;
	}

	std::vector<float> takeSamples()
	{
		std::vector<float> out;
		out.swap(m_samples);
		return out;
	}

private:
	void workerLoop(pa_simple* rec, pa_simple* play, bool record)
	{
		PulseApi& api = pulseApi();
		constexpr size_t kFrames = 1024;
		std::vector<float> buf(kFrames, 0.f);
		int e = 0;
		while (!m_stop.load())
		{
			if (api.readStream(rec, buf.data(), kFrames * sizeof(float), &e) < 0)
			{
				if (!m_stop.load())
				{
					m_error = QStringLiteral("Erro na captura: %1").arg(QString::fromUtf8(pa_strerror(e)));
					m_stop.store(true);
				}
				break;
			}
			float p = 0.f;
			for (float v : buf) { const float a = std::fabs(v); if (a > p) { p = a; } }
			float old = m_peak.load();
			while (p > old && !m_peak.compare_exchange_weak(old, p)) {}
			if (record)
			{
				m_samples.insert(m_samples.end(), buf.begin(), buf.end());
				m_frames.fetch_add(kFrames);
			}
			if (play)
			{
				int we = 0;
				if (api.writeStream(play, buf.data(), kFrames * sizeof(float), &we) < 0)
				{
					// monitoração é opcional: não interrompe a gravação
					play = nullptr;
				}
			}
		}
	}

	Mode m_mode = Mode::Idle;
	pa_simple* m_rec = nullptr;
	pa_simple* m_play = nullptr;
	std::thread m_worker;
	std::atomic<bool> m_stop{false};
	std::atomic<float> m_peak{0.f};
	std::atomic<uint64_t> m_frames{0};
	std::vector<float> m_samples;
	QString m_error;
};

VocalRecorder g_recorder;

struct RecordSession
{
	bool active = false;
	int startTick = 0;
	QDateTime started;
};
RecordSession g_session;

bool g_patMode = true;
bool g_armed = true;
bool g_monitorOn = false;
QString g_status = QStringLiteral("Pronto");
QString g_lastRecording;

bool recordStart(QString* err)
{
	if (g_session.active) { return true; }
	if (!g_armed)
	{
		if (err) { *err = QStringLiteral("Gravação não armada: ligue o botão ARM"); }
		return false;
	}
	Song* song = Engine::getSong();
	if (!song) { if (err) { *err = QStringLiteral("Song indisponível"); } return false; }

	const bool monitor = g_monitorOn;
	if (g_recorder.isMonitoring()) { g_recorder.stop(); }
	const bool wasPlayingSong = song->playMode() == Song::PlayMode::Song && song->isPlaying();
	int startTick = song->getPlayPos(Song::PlayMode::Song).getTicks();
	QString rerr;
	if (!g_recorder.start(true, monitor, &rerr))
	{
		if (err) { *err = rerr; }
		g_status = rerr;
		return false;
	}
	if (wasPlayingSong)
	{
		// continua tocando do ponto atual
	}
	else
	{
		if (song->playMode() == Song::PlayMode::Pattern) { song->stop(); }
		song->playSong();
	}
	g_session.active = true;
	g_session.startTick = startTick;
	g_session.started = QDateTime::currentDateTime();
	g_patMode = false;
	g_status = QStringLiteral("Gravando vocal...");
	return true;
}

QString recordStop(QString* err)
{
	if (!g_session.active)
	{
		if (err) { *err = QStringLiteral("Não há gravação em andamento"); }
		return QString();
	}
	g_session.active = false;
	g_recorder.stop();
	std::vector<float> samples = g_recorder.takeSamples();
	Song* song = Engine::getSong();
	if (song && (song->isPlaying() || song->isPaused())) { song->stop(); }

	const size_t frames = samples.size();
	if (frames < 1000)
	{
		const QString msg = QStringLiteral("Gravação muito curta ou sem áudio");
		if (err) { *err = msg; }
		g_status = msg;
		return QString();
	}

	fldsp::AudioData audio;
	audio.sampleRate = 44100;
	audio.channels = 1;
	audio.samples = std::move(samples);
	const QString dir = recordingsDir();
	const QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
	QString path = dir + "/Vocal_" + stamp + ".wav";
	for (int n = 2; QFileInfo::exists(path); ++n)
	{
		path = dir + QStringLiteral("/Vocal_%1_%2.wav").arg(stamp).arg(n);
	}
	std::string werr;
	if (!fldsp::writeWavFloat(path.toStdString(), audio, &werr))
	{
		const QString msg = QStringLiteral("Falha ao salvar o WAV: %1").arg(QString::fromStdString(werr));
		if (err) { *err = msg; }
		g_status = msg;
		return QString();
	}

	// cria uma SampleTrack com SampleClip na posição em que a gravação começou
	Track* tr = Track::create(Track::Type::Sample, Engine::getSong());
	if (tr)
	{
		tr->setName(QStringLiteral("Vocal %1").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));
		Clip* clip = tr->createClip(TimePos(g_session.startTick));
		if (clip)
		{
			const bool ok = QMetaObject::invokeMethod(clip, "setSampleFile", Qt::DirectConnection,
				Q_ARG(QString, path));
			if (!ok)
			{
				std::fprintf(stderr, "[flrack] aviso: SampleClip::setSampleFile não pôde ser invocado\n");
			}
			LOG("clipe de vocal criado: len=%d ticks, pos=%d", clip->length().getTicks(), clip->startPosition().getTicks());
			clip->setColor(QColor("#e05a5a"));
		}
	}
	g_lastRecording = path;
	g_status = QStringLiteral("Vocal gravado: %1").arg(QFileInfo(path).fileName());
	LOG("vocal salvo em %s (%zu amostras, início tick %d)", qPrintable(path), frames, g_session.startTick);
	return path;
}

void actionPlay()
{
	Song* song = Engine::getSong();
	if (!song) { return; }
	if (song->isPlaying()) { song->togglePause(); return; }
	if (song->isPaused()) { song->togglePause(); return; }
	if (g_patMode && ps() && ps()->numOfPatterns() > 0)
	{
		song->playPattern();
	}
	else
	{
		g_patMode = false;
		song->playSong();
	}
}

void actionStop()
{
	if (g_session.active)
	{
		QString err;
		recordStop(&err);
	}
	Song* song = Engine::getSong();
	if (song && (song->isPlaying() || song->isPaused())) { song->stop(); }
}

void actionRecordToggle()
{
	if (g_session.active)
	{
		QString err;
		const QString p = recordStop(&err);
		if (p.isEmpty() && !err.isEmpty()) { g_status = err; }
	}
	else
	{
		QString err;
		if (!recordStart(&err)) { g_status = err; }
	}
}

void actionMonitorToggle(bool on)
{
	if (g_session.active)
	{
		g_monitorOn = on;
		return;
	}
	if (on)
	{
		QString err;
		if (!g_recorder.start(false, true, &err))
		{
			g_monitorOn = false;
			g_status = err;
		}
		else
		{
			g_monitorOn = true;
			g_status = QStringLiteral("Monitorando microfone");
		}
	}
	else
	{
		if (g_recorder.isMonitoring()) { g_recorder.stop(); }
		g_monitorOn = false;
		g_status = QStringLiteral("Pronto");
	}
}

QString formatDuration(double sec)
{
	const int total = int(sec);
	const int mm = total / 60;
	const int ss = total % 60;
	const int ds = int((sec - total) * 10.0);
	return QStringLiteral("%1:%2.%3").arg(mm, 2, 10, QChar('0')).arg(ss, 2, 10, QChar('0')).arg(ds);
}

// ---------------------------------------------------------------- widgets

class FLMeter : public QWidget
{
public:
	explicit FLMeter(bool compact = false, QWidget* parent = nullptr)
		: QWidget(parent), m_compact(compact)
	{
		if (compact) { setFixedSize(60, 14); }
		else { setFixedSize(340, 24); }
	}
	void setLevel(float v) { m_level = std::clamp(v, 0.f, 1.f); update(); }

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		QRectF r = rect().adjusted(1, 1, -1, -1);
		p.setBrush(QColor(20, 22, 22));
		p.setPen(QPen(QColor(74, 81, 94), 1));
		p.drawRoundedRect(r, 2, 2);
		const int segs = m_compact ? 16 : 36;
		const qreal gap = m_compact ? 1.0 : 2.0;
		const qreal w = (r.width() - gap * (segs + 1)) / segs;
		const qreal shown = std::pow(m_level, 0.45);
		for (int i = 0; i < segs; ++i)
		{
			const qreal x = r.left() + gap + i * (w + gap);
			QRectF s(x, r.top() + 2, w, r.height() - 4);
			const bool on = (double(i) + 0.5) / segs <= shown;
			QColor c(34, 38, 44);
			if (on)
			{
				const double t = double(i) / segs;
				if (t < 0.9)
				{
					c = QColor(int(8 + (2 - 8) * t), int(153 + (238 - 153) * t), int(62 + (137 - 62) * t));
				}
				else { c = QColor(255, 64, 64); }
			}
			p.setPen(Qt::NoPen);
			p.setBrush(c);
			p.drawRect(s);
		}
	}

private:
	float m_level = 0.f;
	bool m_compact = false;
};

// ---------------------------------------------------------------- transporte FL

class FLRecorderWindow : public QWidget
{
public:
	explicit FLRecorderWindow(QWidget* parent = nullptr)
		: QWidget(parent, Qt::Tool)
	{
		setObjectName("flstyleVocalRecorder");
		setWindowTitle(QStringLiteral("Gravação Vocal"));
		setAttribute(Qt::WA_DeleteOnClose, false);
		setMinimumWidth(430);
		setStyleSheet(
			"QWidget#flstyleVocalRecorder { background: #1b1f22; color: #d1d8e4; }"
			"QPushButton { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #636c7a, stop:1 #343840);"
			"  color: #ffffff; border: 1px solid #1e2226; border-top-color: #778394; border-radius: 2px;"
			"  padding: 5px 10px; font-weight: 700; }"
			"QPushButton:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #7c8799, stop:1 #343840); }"
			"QPushButton:checked { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #1b1f22, stop:1 #13161a);"
			"  color: #02ee89; border-color: #4a515e; }"
			"QPushButton#flRecBtn { background: #2a2224; color: #ff5a5a; border-color: #4a3438;"
			"  font-size: 14px; padding: 9px 16px; }"
			"QPushButton#flRecBtn:checked { background: #8f2424; color: #ffffff; border-color: #ff7070; }"
			"QPushButton#flMonBtn:checked { background: #17793b; color: #ffffff; border-color: #02ee89; }"
			"QLabel#recTitle { color: #02ee89; font-weight: 800; font-size: 15px; }"
			"QLabel#recSub { color: #a7b0bd; }"
			"QLabel#recTime { color: #d1d8e4; font-size: 18px; font-weight: 700; }"
			"QFrame#recBox { background: #22262c; border: 1px solid #323940; border-radius: 4px; }"
		);

		auto* root = new QVBoxLayout(this);
		root->setContentsMargins(14, 12, 14, 12);
		root->setSpacing(9);

		auto* title = new QLabel(QStringLiteral("VOCAL RECORDING"));
		title->setObjectName("recTitle");
		root->addWidget(title);
		auto* sub = new QLabel(QStringLiteral("Captura pelo microfone padrão · o áudio entra no Song Editor na posição do playhead"));
		sub->setObjectName("recSub");
		sub->setWordWrap(true);
		root->addWidget(sub);

		auto* box = new QFrame;
		box->setObjectName("recBox");
		auto* bl = new QVBoxLayout(box);
		bl->setContentsMargins(10, 10, 10, 10);
		bl->setSpacing(8);

		auto* btnRow = new QHBoxLayout;
		m_armBtn = new QPushButton(QStringLiteral("ARM"));
		m_armBtn->setCheckable(true);
		m_armBtn->setChecked(g_armed);
		m_armBtn->setToolTip(QObject::tr("Armar a gravação (necessário para gravar)"));
		btnRow->addWidget(m_armBtn);
		m_monBtn = new QPushButton(QStringLiteral("MON"));
		m_monBtn->setObjectName("flMonBtn");
		m_monBtn->setCheckable(true);
		m_monBtn->setChecked(g_monitorOn);
		m_monBtn->setToolTip(QObject::tr("Monitorar a entrada do microfone (cuidado com microfonia em alto-falantes)"));
		btnRow->addWidget(m_monBtn);
		btnRow->addStretch(1);
		bl->addLayout(btnRow);

		auto* recRow = new QHBoxLayout;
		m_recBtn = new QPushButton(QStringLiteral("●  GRAVAR VOCAL"));
		m_recBtn->setObjectName("flRecBtn");
		m_recBtn->setCheckable(true);
		m_recBtn->setFocusPolicy(Qt::NoFocus);
		recRow->addWidget(m_recBtn, 1);
		bl->addLayout(recRow);

		m_meter = new FLMeter(false);
		bl->addWidget(m_meter, 0, Qt::AlignHCenter);

		auto* infoRow = new QHBoxLayout;
		auto* tlab = new QLabel(QStringLiteral("00:00.0"));
		tlab->setObjectName("recTime");
		m_timeLabel = tlab;
		infoRow->addWidget(tlab);
		infoRow->addStretch(1);
		m_inputLabel = new QLabel(QStringLiteral("Entrada: padrão do sistema (PulseAudio/PipeWire)"));
		m_inputLabel->setObjectName("recSub");
		infoRow->addWidget(m_inputLabel);
		bl->addLayout(infoRow);

		m_statusLabel = new QLabel(g_status);
		m_statusLabel->setWordWrap(true);
		m_statusLabel->setStyleSheet("color:#cfcfd4;");
		bl->addWidget(m_statusLabel);

		root->addWidget(box);

		auto* bottom = new QHBoxLayout;
		auto* openDir = new QPushButton(QStringLiteral("Abrir pasta das gravações"));
		openDir->setFocusPolicy(Qt::NoFocus);
		bottom->addWidget(openDir);
		bottom->addStretch(1);
		auto* hint = new QLabel(QStringLiteral("Stop (■) encerra e insere o vocal no Song Editor"));
		hint->setObjectName("recSub");
		bottom->addWidget(hint);
		root->addLayout(bottom);

		connect(m_armBtn, &QPushButton::toggled, this, [this](bool on) {
			g_armed = on;
			if (!on && g_monitorOn && !g_session.active) { actionMonitorToggle(false); }
		});
		connect(m_monBtn, &QPushButton::toggled, this, [this](bool on) {
			if (m_syncing) { return; }
			actionMonitorToggle(on);
		});
		connect(m_recBtn, &QPushButton::clicked, this, [this]() { actionRecordToggle(); });
		connect(openDir, &QPushButton::clicked, this, []() {
			QDesktopServices::openUrl(QUrl::fromLocalFile(recordingsDir()));
		});

		m_timer = new QTimer(this);
		connect(m_timer, &QTimer::timeout, this, [this]() { updateUi(); });
		m_timer->start(40);
		updateUi();
	}

protected:
	void closeEvent(QCloseEvent* e) override
	{
		hide();
		e->ignore();
	}

private:
	void updateUi()
	{
		const float peak = g_recorder.consumePeak();
		m_level = std::max(peak, m_level * 0.86f);
		m_meter->setLevel(m_level);

		const bool rec = g_session.active;
		const bool mon = g_recorder.isMonitoring();
		const bool showTimer = rec || mon;
		const double secs = rec ? double(g_recorder.recordedFrames()) / 44100.0 : 0.0;
		if (m_timeLabel) { m_timeLabel->setText(formatDuration(secs)); }
		if (!showTimer) { m_level *= 0.9f; m_meter->setLevel(m_level); }

		m_syncing = true;
		m_armBtn->setChecked(g_armed);
		m_monBtn->setChecked(g_monitorOn || mon);
		m_recBtn->setChecked(rec);
		m_recBtn->setText(rec ? QStringLiteral("■  PARAR GRAVAÇÃO") : QStringLiteral("●  GRAVAR VOCAL"));
		m_syncing = false;

		QString st = g_status;
		if (rec) { st = QStringLiteral("● Gravando vocal..."); }
		else if (mon) { st = QStringLiteral("Monitorando microfone (MON ativo)"); }
		if (m_statusLabel && m_statusLabel->text() != st) { m_statusLabel->setText(st); }
	}

	QPushButton* m_armBtn = nullptr;
	QPushButton* m_monBtn = nullptr;
	QPushButton* m_recBtn = nullptr;
	FLMeter* m_meter = nullptr;
	QLabel* m_timeLabel = nullptr;
	QLabel* m_inputLabel = nullptr;
	QLabel* m_statusLabel = nullptr;
	QTimer* m_timer = nullptr;
	float m_level = 0.f;
	bool m_syncing = false;
};

void showVocalWindow(bool show);
bool vocalWindowVisible();

class FLCpuMeter : public QWidget
{
public:
	explicit FLCpuMeter(QWidget* parent = nullptr) : QWidget(parent)
	{
		setFixedSize(60, 12);
		setToolTip(QObject::tr("Carga de CPU"));
		auto* t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this]() {
			m_load = Engine::audioEngine() ? Engine::audioEngine()->cpuLoad() : 0;
			update();
		});
		t->start(250);
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		QRectF r = rect().adjusted(1, 1, -1, -1);
		p.setBrush(QColor(20, 22, 22));
		p.setPen(QPen(QColor(74, 81, 94), 1));
		p.drawRoundedRect(r, 2, 2);
		const int segs = 12;
		const qreal gap = 1.0;
		const qreal w = (r.width() - gap * (segs + 1)) / segs;
		const int on = std::clamp((m_load * segs + 50) / 100, 0, segs);
		p.setPen(Qt::NoPen);
		for (int i = 0; i < segs; ++i)
		{
			const qreal x = r.left() + gap + i * (w + gap);
			QRectF sg(x, r.top() + 2, w, r.height() - 4);
			QColor c(34, 38, 44);
			if (i < on)
			{
				const double t = double(i) / segs;
				c = (i >= segs - 2) ? QColor(255, 64, 64)
					: QColor(int(8 + (2 - 8) * t), int(153 + (238 - 153) * t), int(62 + (137 - 62) * t));
			}
			p.setBrush(c);
			p.drawRect(sg);
		}
	}

private:
	int m_load = 0;
};

class FLTransportBar : public QWidget
{
public:
	explicit FLTransportBar(QWidget* mainTool, QWidget* parent = nullptr)
		: QWidget(parent)
	{
		setObjectName("flstyleTransport");
		setAttribute(Qt::WA_StyledBackground, true);
		setStyleSheet(
			"QWidget#flstyleTransport { background: transparent; }"
			"QToolButton#flPatBtn:checked, QToolButton#flSongBtn:checked,"
			"QToolButton#flArmBtn:checked, QToolButton#flMonBtn:checked,"
			"QToolButton#flVocalBtn:checked { color: #02ee89; }"
			"QToolButton#flRecBtn:checked { color: #ff5a5a; }"
		);

		auto* lay = new QHBoxLayout(this);
		lay->setContentsMargins(6, 2, 6, 2);
		lay->setSpacing(2);

		auto addSep = [&]() {
			lay->addSpacing(4);
			auto* sep = new QFrame(this);
			sep->setFixedSize(1, 24);
			sep->setStyleSheet("background: #4a515e; border: none;");
			lay->addWidget(sep, 0, Qt::AlignVCenter);
			lay->addSpacing(4);
		};

		QGridLayout* grid = nullptr;
		if (mainTool) { grid = qobject_cast<QGridLayout*>(mainTool->layout()); }
		auto take = [&](int row, int col) -> QWidget* {
			if (!grid) { return nullptr; }
			QLayoutItem* it = grid->itemAtPosition(row, col);
			QWidget* w = it ? it->widget() : nullptr;
			if (w) { grid->removeWidget(w); }
			return w;
		};
		auto addNative = [&](QWidget* w) {
			if (!w) { return; }
			lay->addWidget(w, 0, Qt::AlignVCenter);
		};

		// Ações principais do projeto (ícones originais do LMMS)
		addNative(take(0, 1)); // novo
		addNative(take(0, 3)); // abrir
		addNative(take(0, 5)); // salvar
		addNative(take(0, 7)); // metrônomo
		addSep();

		auto makeBtn = [&](const QString& text, const QString& tip, int width = -1,
			const char* iconName = nullptr, const QString& objName = QString()) -> QToolButton* {
			auto* b = new QToolButton(this);
			b->setObjectName(objName);
			b->setFocusPolicy(Qt::NoFocus);
			b->setToolTip(tip);
			if (iconName)
			{
				b->setIcon(QIcon(embed::getIconPixmap(iconName)));
				b->setIconSize(QSize(20, 20));
			}
			if (!text.isEmpty()) { b->setText(text); }
			if (width > 0) { b->setFixedWidth(width); }
			b->setFixedHeight(31);
			lay->addWidget(b, 0, Qt::AlignVCenter);
			return b;
		};

		// Transporte compacto no estilo FL Studio, com as cores do LMMS
		m_pat = makeBtn(QStringLiteral("PAT"), QObject::tr("Modo Pattern: Play toca o padrão em loop"),
			32, nullptr, QStringLiteral("flPatBtn"));
		m_pat->setCheckable(true);
		m_pat->setChecked(g_patMode);
		m_song = makeBtn(QStringLiteral("SONG"), QObject::tr("Modo Song: Play toca o Song Editor"),
			40, nullptr, QStringLiteral("flSongBtn"));
		m_song->setCheckable(true);
		m_song->setChecked(!g_patMode);
		lay->addSpacing(2);

		m_stop = makeBtn(QString(), QObject::tr("Parar (e encerrar gravação)"),
			29, "stop", QStringLiteral("flStop"));
		m_play = makeBtn(QString(), QObject::tr("Tocar/Pausar"),
			29, "play", QStringLiteral("flPlay"));
		m_rec = makeBtn(QString(), QObject::tr("Gravar vocal (o mesmo botão encerra e insere o áudio no Song Editor)"),
			29, "record", QStringLiteral("flRec"));
		m_rec->setCheckable(true);
		lay->addSpacing(2);

		m_arm = makeBtn(QStringLiteral("ARM"), QObject::tr("Armar gravação vocal"),
			36, nullptr, QStringLiteral("flArmBtn"));
		m_arm->setCheckable(true);
		m_arm->setChecked(g_armed);
		m_mon = makeBtn(QStringLiteral("MON"), QObject::tr("Monitorar microfone"),
			36, nullptr, QStringLiteral("flMonBtn"));
		m_mon->setCheckable(true);
		m_mon->setChecked(g_monitorOn);
		m_meter = new FLMeter(true, this);
		m_meter->setToolTip(QObject::tr("Nível de entrada do microfone"));
		lay->addWidget(m_meter, 0, Qt::AlignVCenter);
		m_vocal = makeBtn(QStringLiteral("VOCAL"), QObject::tr("Abrir/fechar painel de gravação vocal (F9)"),
			44, nullptr, QStringLiteral("flVocalBtn"));
		m_vocal->setCheckable(true);
		addSep();

		// Tempo e tempo de reprodução nativos do LMMS
		if (QWidget* tempo = take(0, 16))
		{
			tempo->setFixedSize(45, 30);
			addNative(tempo);
		}
		if (QWidget* tdisp = take(1, 16))
		{
			tdisp->setFixedSize(120, 30);
			addNative(tdisp);
		}
		addSep();

		// Janelas principais do LMMS (os demais continuam no menu Ver)
		addNative(take(1, 1)); // Song Editor
		addNative(take(1, 2)); // Pattern Editor
		addNative(take(1, 3)); // Piano Roll
		addNative(take(1, 5)); // Mixer

		lay->addStretch(1);

		// Volume mestre compacto + CPU
		QWidget* volLbl = take(0, 48);
		QWidget* volSlider = take(0, 56);
		if (volLbl)
		{
			if (auto* l = qobject_cast<QLabel*>(volLbl)) { l->setFixedSize(20, 20); }
			lay->addWidget(volLbl, 0, Qt::AlignVCenter);
		}
		if (volSlider)
		{
			if (auto* sl = qobject_cast<QSlider*>(volSlider))
			{
				sl->setTickPosition(QSlider::NoTicks);
				sl->setFixedSize(20, 32);
			}
			lay->addWidget(volSlider, 0, Qt::AlignVCenter);
		}
		lay->addSpacing(4);
		lay->addWidget(new FLCpuMeter(this), 0, Qt::AlignVCenter);

		connect(m_pat, &QToolButton::clicked, this, [this]() {
			g_patMode = true;
			m_pat->setChecked(true);
			m_song->setChecked(false);
			if (Engine::getSong() && Engine::getSong()->isPlaying()
				&& Engine::getSong()->playMode() != Song::PlayMode::Pattern)
			{
				Engine::getSong()->stop();
				Engine::patternStore()->play();
			}
		});
		connect(m_song, &QToolButton::clicked, this, [this]() {
			g_patMode = false;
			m_pat->setChecked(false);
			m_song->setChecked(true);
			if (Engine::getSong() && Engine::getSong()->isPlaying()
				&& Engine::getSong()->playMode() != Song::PlayMode::Song)
			{
				Engine::getSong()->stop();
				Engine::getSong()->playSong();
			}
		});
		connect(m_stop, &QToolButton::clicked, this, []() { actionStop(); });
		connect(m_play, &QToolButton::clicked, this, []() { actionPlay(); });
		connect(m_rec, &QToolButton::clicked, this, []() { actionRecordToggle(); });
		connect(m_arm, &QToolButton::toggled, this, [](bool on) { g_armed = on; });
		connect(m_mon, &QToolButton::toggled, this, [this](bool on) {
			if (m_syncing) { return; }
			actionMonitorToggle(on);
		});
		connect(m_vocal, &QToolButton::clicked, this, []() {
			showVocalWindow(!vocalWindowVisible());
		});

		m_timer = new QTimer(this);
		connect(m_timer, &QTimer::timeout, this, [this]() { updateUi(); });
		m_timer->start(40);
	}

private:
	void updateUi()
	{
		const float peak = g_recorder.consumePeak();
		m_level = std::max(peak, m_level * 0.84f);
		m_meter->setLevel(m_level);

		Song* song = Engine::getSong();
		if (song && !song->isStopped())
		{
			if (song->playMode() == Song::PlayMode::Pattern) { g_patMode = true; }
			else if (song->playMode() == Song::PlayMode::Song) { g_patMode = false; }
		}
		const bool rec = g_session.active;
		const bool mon = g_monitorOn || g_recorder.isMonitoring();
		const bool playing = song && song->isPlaying();
		m_syncing = true;
		m_pat->setChecked(g_patMode);
		m_song->setChecked(!g_patMode);
		m_play->setChecked(playing);
		const char* wantIcon = playing ? "pause" : "play";
		if (m_iconState != (playing ? 1 : 0))
		{
			m_play->setIcon(QIcon(embed::getIconPixmap(wantIcon)));
			m_iconState = playing ? 1 : 0;
		}
		m_rec->setChecked(rec);
		m_arm->setChecked(g_armed);
		m_mon->setChecked(mon);
		m_vocal->setChecked(vocalWindowVisible());
		m_syncing = false;
	}

	QToolButton* m_pat = nullptr;
	QToolButton* m_song = nullptr;
	QToolButton* m_stop = nullptr;
	QToolButton* m_play = nullptr;
	QToolButton* m_rec = nullptr;
	QToolButton* m_arm = nullptr;
	QToolButton* m_mon = nullptr;
	QToolButton* m_vocal = nullptr;
	FLMeter* m_meter = nullptr;
	QTimer* m_timer = nullptr;
	float m_level = 0.f;
	int m_iconState = -1;
	bool m_syncing = false;
};

QPointer<FLRecorderWindow> g_recWin;
QPointer<FLTransportBar> g_transportBar;
bool g_transportInstalled = false;

void showVocalWindow(bool show)
{
	if (!g_recWin)
	{
		QWidget* mw = mainWindowWidget();
		g_recWin = new FLRecorderWindow(mw);
		if (mw)
		{
			const QRect g = mw->geometry();
			g_recWin->move(g.left() + 140, g.top() + 170);
		}
	}
	if (show)
	{
		g_recWin->show();
		g_recWin->raise();
	}
	else { g_recWin->hide(); }
}

bool vocalWindowVisible() { return g_recWin && g_recWin->isVisible(); }

} // namespace

// ---------------------------------------------------------------- API interna

void flpatternDropFiles(const QStringList& paths)
{
	PatternStore* store = ps();
	Song* song = Engine::getSong();
	if (!store || !song || paths.isEmpty()) { return; }

	// Garante um pattern (PatternTrack + PatternClip no Song Editor) antes de
	// criar os canais, para que InstrumentTrack e todos os clips de passos nasçam
	// no padrão atual.
	if (store->numOfPatterns() == 0) { song->addPatternTrack(); }
	const int current = std::max(0, store->currentPattern());
	store->createClipsForPattern(current);

	QWidget* parent = mainWindowWidget();
	int added = 0;
	for (const QString& path : paths)
	{
		fldsp::AudioData audio;
		std::string err;
		if (!fldsp::readAudio(path.toStdString(), audio, &err))
		{
			QMessageBox::warning(parent, QObject::tr("Áudio"),
				QObject::tr("Não foi possível abrir %1:\n%2").arg(path, QString::fromStdString(err)));
			continue;
		}
		auto* it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, store));
		if (!it) { continue; }
		const QString name = sanitizeChannelName(path);
		it->setName(name);
		Instrument* inst = it->loadInstrument(QStringLiteral("audiofileprocessor"));
		if (inst)
		{
			inst->loadFile(path);
			it->setName(name);
			// Em canais de áudio, uma nota no passo dispara a amostra inteira.
			if (auto* mc = dynamic_cast<MidiClip*>(it->getClip(current)))
			{
				mc->setName(name);
			}
		}
		else
		{
			std::fprintf(stderr, "[flrack] falha ao carregar audiofileprocessor para %s\n", qPrintable(path));
		}
		it->createClipsForPattern(std::max(current, store->numOfPatterns() - 1));
		++added;
	}
	LOG("drop pattern: %d canal(is), padrões=%d, atual=%d", added, store->numOfPatterns(), current);
	if (added > 0)
	{
		g_status = QStringLiteral("%1 canal(is) adicionado(s) ao Pattern Editor").arg(added);
		song->setModified();
		if (QWidget* mw = parent)
		{
			QMetaObject::invokeMethod(mw, "togglePatternEditorWin", Qt::DirectConnection, Q_ARG(bool, true));
		}
	}
}

void flrackInit()
{
	// instala o transporte FL assim que a janela principal existir
	QTimer::singleShot(0, QCoreApplication::instance(), []() { fltransportInit(); });
	if (qEnvironmentVariableIsSet("LMMS_FLSTYLE_UI_PEEK"))
	{
		QTimer::singleShot(1800, QCoreApplication::instance(), []() {
			QWidget* mw = mainWindowWidget();
			if (!mw) { return; }
			std::fprintf(stderr, "MW class=%s geo=%d,%d %dx%d\n", mw->metaObject()->className(), mw->x(), mw->y(), mw->width(), mw->height());
			for (QWidget* w : mw->findChildren<QWidget*>())
			{
				QString cn = w->metaObject()->className();
				if (cn.contains("ToolBar") || cn.contains("ToolButton") || cn.contains("ToolButton") || w->objectName().contains("tool", Qt::CaseInsensitive) || cn.contains("Pattern") || cn.contains("SongEditor") || cn.contains("TimeDisplay") || cn.contains("Tempo"))
				{
					std::fprintf(stderr, "W %s name='%s' geo=%d,%d %dx%d vis=%d text='%s'\n", qPrintable(cn), qPrintable(w->objectName()), w->mapTo(mw, QPoint(0,0)).x(), w->mapTo(mw, QPoint(0,0)).y(), w->width(), w->height(), int(w->isVisible()), qPrintable(w->property("text").toString()));
				}
			}
			if (QWidget* tb = mw->findChild<QWidget*>("mainToolbar"))
			{
				std::fprintf(stderr, "TB geo=%d,%d %dx%d layout=%s\n", tb->x(), tb->y(), tb->width(), tb->height(), tb->layout() ? tb->layout()->metaObject()->className() : "none");
				for (QObject* o : tb->children())
				{
					QWidget* cw = qobject_cast<QWidget*>(o);
					if (!cw) continue;
					int r=-1,c=-1,rs=0,cs=0;
					if (auto* g = qobject_cast<QGridLayout*>(tb->layout())) g->getItemPosition(tb->layout()->indexOf(cw), &r, &c, &rs, &cs);
					std::fprintf(stderr, "TBC %s name='%s' geo=%d,%d %dx%d grid=%d,%d %dx%d vis=%d text='%s'\n", cw->metaObject()->className(), qPrintable(cw->objectName()), cw->x(), cw->y(), cw->width(), cw->height(), r,c,rs,cs, int(cw->isVisible()), qPrintable(cw->property("text").toString()));
				}
			}
			QMetaObject::invokeMethod(mw, "togglePatternEditorWin", Qt::DirectConnection, Q_ARG(bool, true));
			QTimer::singleShot(600, qApp, [mw]() {
				mw->grab().save("/tmp/opencode/peek_main_pattern.png");
				for (QWidget* w : qApp->topLevelWidgets())
				{
					if (QString(w->metaObject()->className()).contains("PatternEditor"))
					{
						std::fprintf(stderr, "PE top=%s geo=%d,%d %dx%d\n", w->metaObject()->className(), w->x(), w->y(), w->width(), w->height());
						w->grab().save("/tmp/opencode/peek_pattern_editor.png");
					}
				}
				for (QWidget* w : qApp->allWidgets())
				{
					QString cn = w->metaObject()->className();
					if (cn.contains("PatternEditor"))
					{
						std::fprintf(stderr, "PEW %s geo=%d,%d %dx%d\n", qPrintable(cn), w->width(), w->height(), w->window()->width(), w->window()->height());
						w->grab().save("/tmp/opencode/peek_pattern_editor_widget.png");
					}
				}
			});
		});
	}
}

// ---------------------------------------------------------------- transporte init

void fltransportInit()
{
	if (g_transportInstalled) { return; }
	QWidget* mw = mainWindowWidget();
	QMainWindow* qmw = qobject_cast<QMainWindow*>(mw);
	if (!qmw)
	{
		QTimer::singleShot(150, qApp, []() { fltransportInit(); });
		return;
	}
	QWidget* mainTool = qmw->findChild<QWidget*>("mainToolbar");
	auto* mainGrid = mainTool ? qobject_cast<QGridLayout*>(mainTool->layout()) : nullptr;
	if (!mainTool || !mainGrid || !mainGrid->itemAtPosition(0, 1))
	{
		// a janela principal ainda está montando a barra nativa: tenta de novo
		QTimer::singleShot(150, qApp, []() { fltransportInit(); });
		return;
	}
	g_transportInstalled = true;

	if (!qmw->findChild<QToolBar*>("flstyleTransportBar"))
	{
		auto* tb = new QToolBar(qmw);
		tb->setObjectName("flstyleTransportBar");
		tb->setWindowTitle(QStringLiteral("FL Studio Transport"));
		tb->setFloatable(false);
		tb->setMovable(false);
		tb->setContextMenuPolicy(Qt::PreventContextMenu);
		g_transportBar = new FLTransportBar(mainTool, tb);
		tb->addWidget(g_transportBar);
		qmw->addToolBar(Qt::TopToolBarArea, tb);
		// a barra nativa foi reorganizada dentro da barra compacta
		if (mainTool) { mainTool->hide(); }
	}
	auto* scPat = new QShortcut(QKeySequence(Qt::Key_F6), mw);
	QObject::connect(scPat, &QShortcut::activated, mw, [mw]() {
		QMetaObject::invokeMethod(mw, "togglePatternEditorWin", Qt::DirectConnection);
	});
	auto* scVocal = new QShortcut(QKeySequence(Qt::Key_F9), mw);
	QObject::connect(scVocal, &QShortcut::activated, mw, []() { showVocalWindow(!vocalWindowVisible()); });
	auto* scRec = new QShortcut(QKeySequence(Qt::Key_F10), mw);
	QObject::connect(scRec, &QShortcut::activated, mw, []() { actionRecordToggle(); });
	LOG("transporte FL instalado");
}

void fltransportStopEverything()
{
	actionStop();
}

bool fltransportIsRecording()
{
	return g_session.active;
}

bool fltransportVocalVisible()
{
	return vocalWindowVisible();
}

void fltransportShowVocalWindow(bool show)
{
	showVocalWindow(show);
}

// ---------------------------------------------------------------- autotestes

namespace
{

void pumpEvents(int ms)
{
	QEventLoop l;
	QTimer::singleShot(ms, &l, &QEventLoop::quit);
	l.exec();
}

bool waitForCond(const std::function<bool()>& cond, int timeoutMs)
{
	for (int t = 0; t < timeoutMs; t += 50)
	{
		if (cond()) { return true; }
		pumpEvents(50);
	}
	return cond();
}

QWidget* findSongEditorWidget()
{
	for (QWidget* w : qApp->allWidgets())
	{
		if (std::strcmp(w->metaObject()->className(), "lmms::gui::SongEditor") == 0) { return w; }
	}
	return nullptr;
}

void writeDrumSample(const QString& path, int kind)
{
	fldsp::AudioData a;
	a.sampleRate = 44100;
	a.channels = 1;
	const int n = 4000;
	a.samples.resize(n);
	unsigned rng = 777u + unsigned(kind) * 123u;
	for (int i = 0; i < n; ++i)
	{
		const double x = double(i) / a.sampleRate;
		float v = 0.f;
		if (kind == 0)
		{
			v = float(0.9 * std::sin(2 * M_PI * (55 * x + 80 * (1 - std::exp(-35 * x)) / 35)) * std::exp(-22 * x));
		}
		else
		{
			rng = rng * 1664525u + 1013904223u;
			const float noise = float((rng >> 8) & 0xFFFF) / 32768.f - 1.f;
			v = float(0.8 * noise * std::exp(-40 * x));
		}
		a.samples[i] = v;
	}
	fldsp::writeWavFloat(path.toStdString(), a);
}

void sendFileDrop(QWidget* se, const QPoint& global, const QStringList& files)
{
	QMimeData md;
	QList<QUrl> urls;
	for (const QString& f : files) { urls << QUrl::fromLocalFile(f); }
	md.setUrls(urls);
	const QPoint local = se->mapFromGlobal(global);
	QDragEnterEvent enter(local, Qt::CopyAction, &md, Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(se, &enter);
	QDropEvent drop(QPointF(local), Qt::CopyAction, &md, Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(se, &drop);
}

} // namespace

void flrackSelfTest()
{
	fltransportInit();
	QWidget* se = findSongEditorWidget();
	if (!se)
	{
		std::fprintf(stderr, "[flrack-test] SongEditor não encontrado\n");
		return;
	}
	// abre o Pattern Editor nativo para testar o drop nele
	if (QWidget* mw = mainWindowWidget())
	{
		QMetaObject::invokeMethod(mw, "togglePatternEditorWin", Qt::DirectConnection, Q_ARG(bool, true));
	}
	pumpEvents(400);
	QWidget* peWindow = nullptr;
	for (QWidget* w : qApp->topLevelWidgets())
	{
		if (w->inherits("lmms::gui::PatternEditorWindow")) { peWindow = w; break; }
	}
	if (!peWindow)
	{
		for (QWidget* w : qApp->allWidgets())
		{
			if (w->inherits("lmms::gui::PatternEditorWindow")) { peWindow = w; break; }
		}
	}
	if (!peWindow)
	{
		std::fprintf(stderr, "[flrack-test] PatternEditorWindow não encontrado\n");
		return;
	}

	const QString kick = "/tmp/flstyle_kick.wav";
	const QString snare = "/tmp/flstyle_snare.wav";
	writeDrumSample(kick, 0);
	writeDrumSample(snare, 1);
	qunsetenv("LMMS_FLSTYLE_CLIPDROP");
	int channels0 = 0;
	for (Track* t : Engine::patternStore()->tracks()) { if (t->type() == Track::Type::Instrument) { ++channels0; } }
	const int pats0 = Engine::patternStore()->numOfPatterns();
	const int sampleTracks0 = int(Engine::getSong()->tracks().size());

	// drop de áudio no Pattern Editor nativo (janela e editor)
	QWidget* pe = nullptr;
	for (QWidget* w : peWindow->findChildren<QWidget*>())
	{
		if (w->inherits("lmms::gui::PatternEditor") && !w->inherits("lmms::gui::PatternEditorWindow")) { pe = w; break; }
	}
	if (!pe) { pe = peWindow; }
	QPoint ppt(pe->width() / 3, std::max(40, pe->height() / 2));
	sendFileDrop(pe, pe->mapToGlobal(ppt), QStringList{kick, snare});
	const bool ok = waitForCond([&]() {
		int n = 0;
		for (Track* t : Engine::patternStore()->tracks()) { if (t->type() == Track::Type::Instrument) { ++n; } }
		return n >= channels0 + 2 && Engine::patternStore()->numOfPatterns() >= std::max(1, pats0);
	}, 15000);
	pumpEvents(500);
	int channels1 = 0;
	Track* firstChannel = nullptr;
	for (Track* t : Engine::patternStore()->tracks())
	{
		if (t->type() == Track::Type::Instrument) { ++channels1; if (!firstChannel) { firstChannel = t; } }
	}
	QString firstClipClass;
	int firstClipSteps = 0;
	if (firstChannel)
	{
		const int p = std::max(0, Engine::patternStore()->currentPattern());
		if (int(firstChannel->numOfClips()) > p)
		{
			if (Clip* c = firstChannel->getClip(p)) { firstClipClass = c->metaObject()->className(); }
			if (auto* mc = dynamic_cast<MidiClip*>(firstChannel->getClip(p)))
			{
				firstClipSteps = int(mc->length().getTicks() > 0 ? int(std::lround(double(mc->length().getTicks()) / std::max(1.0, double(TimePos::ticksPerBar()) / 16.0))) : 0);
			}
		}
	}
	std::fprintf(stderr, "[flrack-test] drop no Pattern Editor: ok=%d, canais %d -> %d, padrões %d -> %d, clipe=%s, passos~%d, songTracks %d -> %d\n",
		int(ok), channels0, channels1, pats0, Engine::patternStore()->numOfPatterns(),
		qPrintable(firstClipClass), firstClipSteps, sampleTracks0, int(Engine::getSong()->tracks().size()));
	if (ok && firstChannel)
	{
		const int p = std::max(0, Engine::patternStore()->currentPattern());
		MidiClip* mc = nullptr;
		if (int(firstChannel->numOfClips()) > p) { mc = dynamic_cast<MidiClip*>(firstChannel->getClip(p)); }
		if (mc)
		{
			mc->setStep(0, true);
			mc->setStep(4, true);
			mc->setStep(8, true);
			Engine::patternStore()->updatePatternTrack(mc);
			pumpEvents(100);
			int active = 0;
			for (int s = 0; s < 16; ++s) { if (mc->noteAtStep(s)) { ++active; } }
			std::fprintf(stderr, "[flrack-test] passos ativos no canal '%s': %d (esperado 3), padrão %d\n",
				qPrintable(firstChannel->name()), active, p);
			Engine::getSong()->playPattern();
			pumpEvents(300);
			const bool playing = Engine::getSong()->isPlaying()
				&& Engine::getSong()->playMode() == Song::PlayMode::Pattern;
			const auto pos = Engine::getSong()->getPlayPos(Song::PlayMode::Pattern).getTicks();
			Engine::getSong()->stop();
			pumpEvents(80);
			std::fprintf(stderr, "[flrack-test] play pattern: tocando=%d, pos=%d ticks\n", int(playing), pos);
		}
		else { std::fprintf(stderr, "[flrack-test] FALHA: sem MidiClip no canal\n"); }
	}
	if (QWidget* mw = mainWindowWidget()) { mw->grab().save("/tmp/flstyle_main_with_transport.png"); }
	if (peWindow) { peWindow->grab().save("/tmp/flstyle_pattern_editor.png"); }

	// drop no Song Editor deve continuar criando clipe linear em SampleTrack
	{
		const int st0 = [&]() { int n = 0; for (Track* t : Engine::getSong()->tracks()) { if (t->type() == Track::Type::Sample) { ++n; } } return n; }();
		QPoint pt(se->width() / 2, std::max(60, se->height() / 3));
		sendFileDrop(se, se->mapToGlobal(pt), QStringList{kick});
		const bool okSong = waitForCond([&]() {
			int n = 0, clips = 0;
			for (Track* t : Engine::getSong()->tracks())
			{
				if (t->type() == Track::Type::Sample) { ++n; clips += int(t->numOfClips()); }
			}
			return n > st0 && clips > 0;
		}, 15000);
		pumpEvents(400);
		int st1 = 0, clips = 0;
		for (Track* t : Engine::getSong()->tracks())
		{
			if (t->type() == Track::Type::Sample) { ++st1; clips += int(t->numOfClips()); }
		}
		std::fprintf(stderr, "[flrack-test] drop no Song Editor: ok=%d, SampleTracks %d -> %d, clipes=%d\n",
			int(okSong), st0, st1, clips);
	}

	// teste de gravação: usa o microfone padrão via PulseAudio se disponível
	if (!qEnvironmentVariableIsSet("LMMS_FLSTYLE_NORECTEST"))
	{
		showVocalWindow(true);
		pumpEvents(200);
		g_armed = true;
		QString err;
		const bool started = recordStart(&err);
		std::fprintf(stderr, "[flrack-test] gravação iniciada=%d (%s)\n", int(started), qPrintable(err));
		if (started)
		{
			pumpEvents(1200);
			QString serr;
			const QString path = recordStop(&serr);
			const int sampleTracks = [&]() {
				int n = 0;
				for (Track* t : Engine::getSong()->tracks()) { if (t->type() == Track::Type::Sample) { ++n; } }
				return n;
			}();
			std::fprintf(stderr, "[flrack-test] gravação parada: arquivo=%s (%s), faixas de amostra=%d, erro_captura='%s'\n",
				qPrintable(path), qPrintable(serr), sampleTracks, qPrintable(g_recorder.lastError()));
			if (!path.isEmpty() && QFileInfo::exists(path))
			{
				fldsp::AudioData rec;
				const bool ok2 = fldsp::readAudio(path.toStdString(), rec);
				std::fprintf(stderr, "[flrack-test] WAV gravado: %d Hz, %d canal(is), %.3f s (lido=%d)\n",
					rec.sampleRate, rec.channels, rec.durationSec(), int(ok2));
				Track* vocalTrack = nullptr;
				for (Track* t : Engine::getSong()->tracks())
				{
					if (t->type() == Track::Type::Sample && t->name().startsWith("Vocal")) { vocalTrack = t; break; }
				}
				Clip* vc = (vocalTrack && vocalTrack->numOfClips() > 0) ? vocalTrack->getClip(vocalTrack->numOfClips() - 1) : nullptr;
				std::fprintf(stderr, "[flrack-test] clipe de vocal: faixa=%s, clipes=%d, len=%d ticks\n",
					vocalTrack ? qPrintable(vocalTrack->name()) : "(nenhuma)",
					vocalTrack ? int(vocalTrack->numOfClips()) : 0,
					vc ? vc->length().getTicks() : 0);
			}
		}
	}
	if (g_recWin) { g_recWin->grab().save("/tmp/flstyle_vocalrec.png"); }
	if (QWidget* mw = mainWindowWidget()) { mw->grab().save("/tmp/flstyle_main_with_transport.png"); }
	fltransportStopEverything();
}

void fltransportSelfTest()
{
	fltransportInit();
	std::fprintf(stderr, "[flrack-test] transporte instalado=%d, barra=%d, ARM=%d, MON=%d\n",
		int(g_transportInstalled), int(g_transportBar != nullptr), int(g_armed), int(g_monitorOn));
}
