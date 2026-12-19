// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * libflstyle.so - atalhos estilo FL Studio para o LMMS 1.3.0-alpha (34aab9f)
 *
 * Song Editor : Ctrl+C copiar, Ctrl+X recortar, Ctrl+V colar (no cursor de reprodução,
 *               na trilha sob o mouse) e Ctrl+B duplicar a seleção logo depois dela.
 *               Sem seleção, Ctrl+C/X/B agem no clipe sob o mouse.
 * Piano Roll  : Ctrl+A seleciona as notas na hora (sem precisar soltar o Ctrl) e
 *               Ctrl+B duplica as notas selecionadas logo depois delas.
 *
 * É carregado pelo PluginFactory do LMMS (qualquer lib*.so sem lmms_plugin_main
 * é tratada como biblioteca auxiliar). Trabalha só com a API exportada do
 * modelo (Song/Track/Clip/MidiClip/DataFile) e com o Qt.
 */
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDomDocument>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QAction>
#include <QActionGroup>
#include <QTimer>
#include <QPointer>
#include <QLineEdit>
#include <QAbstractSpinBox>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QComboBox>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include <link.h>

#include "Engine.h"
#include "AudioEngine.h"
#include "Song.h"
#include "Track.h"
#include "TrackContainer.h"
#include "Clip.h"
#include "AutomationClip.h"
#include "MidiClip.h"
#include "Note.h"
#include "DataFile.h"
#include "Rubberband.h"
#include "ClipView.h"
#include "TrackView.h"
#include "PianoRoll.h"

using namespace lmms;
using namespace lmms::gui;

// definido em flaudio.cpp (arrastar áudio, BPM, editor de clipe de áudio)
bool flaudioHandleEvent(QObject* watched, QEvent* ev);
void flaudioSelfTest();
// definido em flrack.cpp (drop no Pattern Editor nativo, transporte e gravação vocal FL)
#include "flrack.h"

namespace
{

constexpr const char* kExpectedBuildId = "222f412494b135778b09aafd91cc9921c7e4e4f1";
constexpr const char* kMimeStringPair = "application/x-lmms-stringpair";

bool debugOn()
{
	static const bool d = qEnvironmentVariableIsSet("LMMS_FLSTYLE_DEBUG");
	return d;
}
#define LOG(...) do { if (debugOn()) { std::fprintf(stderr, "[flstyle] " __VA_ARGS__); std::fputc('\n', stderr); } } while (0)

// ---------------------------------------------------------------- utilidades

QWidget* ancestorOfClass(QWidget* w, const char* cls)
{
	for (; w; w = w->parentWidget())
	{
		if (w->metaObject() && std::strcmp(w->metaObject()->className(), cls) == 0) { return w; }
	}
	return nullptr;
}

// Como ancestorOfClass, mas aceita subclasses (usa QObject::inherits).
QWidget* ancestorInheriting(QWidget* w, const char* cls)
{
	for (; w; w = w->parentWidget())
	{
		if (w->inherits(cls)) { return w; }
	}
	return nullptr;
}

bool isTextInput(QWidget* w)
{
	if (qobject_cast<QLineEdit*>(w) || qobject_cast<QAbstractSpinBox*>(w)
		|| qobject_cast<QTextEdit*>(w) || qobject_cast<QPlainTextEdit*>(w)) { return true; }
	if (auto* cb = qobject_cast<QComboBox*>(w)) { return cb->isEditable(); }
	return false;
}

// Lê o build-id do executável principal (primeiro objeto de dl_iterate_phdr).
QByteArray mainExeBuildId()
{
	QByteArray result;
	dl_iterate_phdr([](dl_phdr_info* info, size_t, void* data) -> int {
		auto* out = static_cast<QByteArray*>(data);
		for (int i = 0; i < info->dlpi_phnum; ++i)
		{
			const ElfW(Phdr)& ph = info->dlpi_phdr[i];
			if (ph.p_type != PT_NOTE) { continue; }
			const char* p = reinterpret_cast<const char*>(info->dlpi_addr + ph.p_vaddr);
			const char* end = p + ph.p_memsz;
			while (p + sizeof(ElfW(Nhdr)) <= end)
			{
				auto* nh = reinterpret_cast<const ElfW(Nhdr)*>(p);
				const char* name = p + sizeof(ElfW(Nhdr));
				const char* desc = name + ((nh->n_namesz + 3) & ~3u);
				if (nh->n_type == NT_GNU_BUILD_ID) { *out = QByteArray(desc, nh->n_descsz).toHex(); return 1; }
				p = desc + ((nh->n_descsz + 3) & ~3u);
			}
		}
		return 1; // só o primeiro (executável principal)
	}, &result);
	return result;
}

enum class Ctx { None, Song, PianoRoll };

struct Context
{
	Ctx kind = Ctx::None;
	QWidget* songEditor = nullptr;   // lmms::gui::SongEditor
	QWidget* songWindow = nullptr;   // lmms::gui::SongEditorWindow
	QWidget* pianoRoll = nullptr;    // lmms::gui::PianoRoll
};

Context contextFor(QWidget* w)
{
	Context c;
	if (!w) { return c; }
	if (QWidget* win = ancestorOfClass(w, "lmms::gui::SongEditorWindow"))
	{
		c.kind = Ctx::Song;
		c.songWindow = win;
		for (QWidget* child : win->findChildren<QWidget*>())
		{
			if (std::strcmp(child->metaObject()->className(), "lmms::gui::SongEditor") == 0) { c.songEditor = child; break; }
		}
		if (!c.songEditor) { c = Context{}; }
		return c;
	}
	if (QWidget* win = ancestorOfClass(w, "lmms::gui::PianoRollWindow"))
	{
		for (QWidget* child : win->findChildren<QWidget*>())
		{
			if (std::strcmp(child->metaObject()->className(), "lmms::gui::PianoRoll") == 0)
			{
				c.kind = Ctx::PianoRoll;
				c.pianoRoll = child;
				break;
			}
		}
	}
	return c;
}

int trackIndexOf(Track* t)
{
	const auto& tracks = Engine::getSong()->tracks();
	auto it = std::find(tracks.begin(), tracks.end(), t);
	return it == tracks.end() ? -1 : int(std::distance(tracks.begin(), it));
}

// ----------------------------------------------------------- Song Editor

std::vector<ClipView*> allClipViews(QWidget* songEditor)
{
	std::vector<ClipView*> out;
	for (QWidget* w : songEditor->findChildren<QWidget*>())
	{
		if (w->inherits("lmms::gui::ClipView")) { out.push_back(static_cast<ClipView*>(w)); }
	}
	return out;
}

std::vector<ClipView*> selectedClipViews(QWidget* songEditor)
{
	std::vector<ClipView*> sel;
	for (ClipView* cv : allClipViews(songEditor))
	{
		auto* so = static_cast<selectableObject*>(cv);
		Clip* clip = cv->getClip();
		if (!so->isSelected() || !clip || !clip->getTrack()) { continue; }
		if (trackIndexOf(clip->getTrack()) < 0) { continue; } // sanidade
		sel.push_back(cv);
	}
	// ordem estável: trilha, depois posição
	std::sort(sel.begin(), sel.end(), [](ClipView* a, ClipView* b) {
		int ta = trackIndexOf(a->getClip()->getTrack()), tb = trackIndexOf(b->getClip()->getTrack());
		if (ta != tb) { return ta < tb; }
		return a->getClip()->startPosition() < b->getClip()->startPosition();
	});
	return sel;
}

// Seleção atual; se não houver, o clipe sob o cursor (como o "Copiar" do menu de contexto,
// já que no LMMS um simples clique não seleciona o clipe).
std::vector<ClipView*> selectionOrHovered(QWidget* songEditor)
{
	auto sel = selectedClipViews(songEditor);
	if (!sel.empty()) { return sel; }
	QWidget* w = QApplication::widgetAt(QCursor::pos());
	if (QWidget* cvw = ancestorInheriting(w, "lmms::gui::ClipView"))
	{
		auto* cv = static_cast<ClipView*>(cvw);
		Clip* clip = cv->getClip();
		if (clip && clip->getTrack() && trackIndexOf(clip->getTrack()) >= 0) { sel.push_back(cv); }
	}
	return sel;
}

// Monta o mesmo "DataFile" que o ClipView::copy do LMMS; devolve "clip_<tipo>:<xml>".
QString buildClipString(const std::vector<ClipView*>& sel)
{
	Clip* grabbed = sel.front()->getClip();
	Track* gt = grabbed->getTrack();
	TrackContainer* tc = gt->trackContainer();

	DataFile dataFile(DataFile::Type::DragNDropData);
	QDomElement clipParent = dataFile.createElement("clips");
	for (ClipView* cv : sel)
	{
		Clip* clip = cv->getClip();
		Track* t = clip->getTrack();
		QDomElement el = dataFile.createElement("clip");
		el.setAttribute("trackIndex", trackIndexOf(t));
		el.setAttribute("trackType", static_cast<int>(t->type()));
		el.setAttribute("trackName", t->name());
		clip->saveState(dataFile, el);
		clipParent.appendChild(el);
	}
	dataFile.content().appendChild(clipParent);

	QDomElement meta = dataFile.createElement("copyMetadata");
	meta.setAttribute("initialTrackIndex", trackIndexOf(gt));
	meta.setAttribute("trackContainerId", tc->id());
	meta.setAttribute("grabbedClipPos", grabbed->startPosition());
	dataFile.content().appendChild(meta);

	return QString("clip_%1:%2").arg(static_cast<int>(gt->type())).arg(dataFile.toString());
}

void putOnClipboard(const QString& pair)
{
	auto* md = new QMimeData;
	md->setData(kMimeStringPair, pair.toUtf8());
	QApplication::clipboard()->setMimeData(md, QClipboard::Clipboard);
}

// Cola o conteúdo de `pair`. O clipe mais à esquerda cai em `destPos`; as trilhas
// são deslocadas por `trackShift` em relação às trilhas de origem.
int pasteClipString(QWidget* songEditor, const QString& pair, int destPos, int trackShift, bool avoidSelf)
{
	const QString key = pair.section(':', 0, 0);
	const QString value = pair.section(':', 1, -1);
	if (!key.startsWith("clip_") || value.isEmpty()) { return 0; }

	DataFile dataFile(value.toUtf8());
	QDomElement clipParent = dataFile.content().firstChildElement("clips");
	QDomNodeList nodes = clipParent.childNodes();
	if (nodes.isEmpty()) { return 0; }

	const auto& tracks = Engine::getSong()->tracks();

	// valida: todas as trilhas de destino existem e são do mesmo tipo
	int leftmost = INT_MAX;
	for (int i = 0; i < nodes.length(); ++i)
	{
		QDomElement outer = nodes.item(i).toElement();
		QDomElement clipEl = outer.firstChildElement();
		int ti = outer.attribute("trackIndex").toInt() + trackShift;
		if (ti < 0 || ti >= int(tracks.size())) { return 0; }
		if (static_cast<int>(tracks[ti]->type()) != outer.attribute("trackType").toInt()) { return 0; }
		leftmost = std::min(leftmost, clipEl.attribute("pos").toInt());
	}

	int offset = destPos - leftmost;
	if (avoidSelf && offset == 0 && trackShift == 0) { offset += TimePos::ticksPerBar(); }
	if (leftmost + offset < 0) { offset = -leftmost; }

	// tira a seleção antiga
	for (ClipView* cv : allClipViews(songEditor)) { static_cast<selectableObject*>(cv)->setSelected(false); }

	// ponto de desfazer, uma vez por trilha afetada
	std::vector<Track*> journaled;
	int created = 0;
	for (int i = 0; i < nodes.length(); ++i)
	{
		QDomElement outer = nodes.item(i).toElement();
		QDomElement clipEl = outer.firstChildElement();
		Track* t = tracks[outer.attribute("trackIndex").toInt() + trackShift];
		if (std::find(journaled.begin(), journaled.end(), t) == journaled.end())
		{
			t->addJournalCheckPoint();
			journaled.push_back(t);
		}
		const TimePos pos(clipEl.attribute("pos").toInt() + offset);
		Clip* clip = t->createClip(pos);
		clip->restoreState(clipEl);
		clip->movePosition(pos);
		clip->selectViewOnCreate(true);
		++created;
	}
	AutomationClip::resolveAllIDs();
	return created;
}

void removeClips(const std::vector<ClipView*>& sel)
{
	std::vector<Track*> journaled;
	for (ClipView* cv : sel)
	{
		Clip* clip = cv->getClip();
		Track* t = clip->getTrack();
		if (std::find(journaled.begin(), journaled.end(), t) == journaled.end())
		{
			t->addJournalCheckPoint();
			journaled.push_back(t);
		}
		cv->close();
		{
			auto guard = Engine::audioEngine()->requestChangesGuard();
			t->removeClip(clip);
		}
		clip->deleteLater();
	}
}

int totalClips()
{
	int n = 0;
	for (Track* t : Engine::getSong()->tracks()) { n += t->numOfClips(); }
	return n;
}

// Trilha sob o cursor do mouse (ou -1)
int hoveredTrackIndex()
{
	QWidget* w = QApplication::widgetAt(QCursor::pos());
	if (QWidget* tv = ancestorInheriting(w, "lmms::gui::TrackView"))
	{
		return trackIndexOf(static_cast<TrackView*>(tv)->getTrack());
	}
	return -1;
}

bool songCopy(const Context& c, bool cut)
{
	auto sel = selectionOrHovered(c.songEditor);
	if (sel.empty()) { return false; }
	putOnClipboard(buildClipString(sel));
	LOG("%s: %zu clipe(s)", cut ? "recortar" : "copiar", sel.size());
	if (cut) { removeClips(sel); }
	return true;
}

bool songPaste(const Context& c)
{
	const QMimeData* md = QApplication::clipboard()->mimeData(QClipboard::Clipboard);
	if (!md || !md->hasFormat(kMimeStringPair)) { return false; }
	const QString pair = QString::fromUtf8(md->data(kMimeStringPair));
	if (!pair.startsWith("clip_")) { return false; }

	int shift = 0;
	const int hov = hoveredTrackIndex();
	if (hov >= 0)
	{
		DataFile df(pair.section(':', 1, -1).toUtf8());
		const int initial = df.content().firstChildElement("copyMetadata").attribute("initialTrackIndex").toInt();
		shift = hov - initial;
	}
	const int dest = Engine::getSong()->getPlayPos(Song::PlayMode::Song).getTicks();
	int n = pasteClipString(c.songEditor, pair, dest, shift, true);
	if (n == 0 && shift != 0) { n = pasteClipString(c.songEditor, pair, dest, 0, true); } // tipo de trilha incompatível
	LOG("colar: %d clipe(s) no ponto %d (deslocamento de trilha %d)", n, dest, shift);
	return n > 0;
}

bool songDuplicate(const Context& c)
{
	auto sel = selectionOrHovered(c.songEditor);
	if (sel.empty()) { return false; }
	int minStart = INT_MAX, maxEnd = 0;
	for (ClipView* cv : sel)
	{
		minStart = std::min<int>(minStart, cv->getClip()->startPosition().getTicks());
		maxEnd = std::max<int>(maxEnd, cv->getClip()->endPosition().getTicks());
	}
	const int n = pasteClipString(c.songEditor, buildClipString(sel), maxEnd, 0, false);
	LOG("duplicar: %d clipe(s), copiados para o ponto %d (início da seleção: %d)", n, maxEnd, minStart);
	return n > 0;
}

// ----------------------------------------------------------- Piano Roll

// Ctrl+A no Piano Roll do LMMS só define uma região; as notas só viram "selecionadas"
// quando o Ctrl é solto. Aqui marcamos as notas na hora, para Ctrl+A -> Ctrl+C/B
// funcionar sem soltar o Ctrl.
bool pianoSelectAll(const Context& c)
{
	auto* pr = static_cast<PianoRoll*>(c.pianoRoll);
	MidiClip* clip = const_cast<MidiClip*>(pr->currentMidiClip());
	if (!clip || clip->notes().empty()) { return false; }
	for (Note* n : clip->notes()) { n->setSelected(true); }
	pr->update();
	LOG("piano roll: selecionou todas as %zu nota(s)", clip->notes().size());
	return true;
}

bool pianoDuplicate(const Context& c)
{
	auto* pr = static_cast<PianoRoll*>(c.pianoRoll);
	MidiClip* clip = const_cast<MidiClip*>(pr->currentMidiClip());
	if (!clip) { return false; }

	std::vector<Note> sel;
	int minStart = INT_MAX, maxEnd = 0;
	for (const Note* n : clip->notes())
	{
		if (!n->selected()) { continue; }
		sel.push_back(*n);
		minStart = std::min<int>(minStart, n->pos().getTicks());
		maxEnd = std::max<int>(maxEnd, n->endPos().getTicks());
	}
	if (sel.empty()) { return false; }

	// desloca pelo comprimento da seleção, arredondado para cima ao próximo tempo (1/4)
	const int beat = TimePos::ticksPerBar() / 4;
	const int span = ((maxEnd - minStart + beat - 1) / beat) * beat;

	clip->addJournalCheckPoint();
	for (Note* n : clip->notes()) { n->setSelected(false); }
	for (Note& n : sel)
	{
		Note copy(n);
		copy.setPos(n.pos() + span);
		copy.setSelected(true);
		clip->addNote(copy, false);
	}
	clip->rearrangeAllNotes();
	pr->update();
	LOG("piano roll: duplicou %zu nota(s) com deslocamento %d", sel.size(), span);
	return true;
}

// ----------------------------------------------------------- filtro de eventos

class Filter : public QObject
{
public:
	explicit Filter(QObject* parent) : QObject(parent) {}

	bool eventFilter(QObject* watched, QEvent* ev) override
	{
		switch (ev->type())
		{
		case QEvent::KeyPress: return onKey(watched, static_cast<QKeyEvent*>(ev));
		case QEvent::DragEnter:
		case QEvent::DragMove:
		case QEvent::Drop:
		case QEvent::MouseButtonDblClick:
			return flaudioHandleEvent(watched, ev);
		default: return false;
		}
	}

private:
	bool onKey(QObject* watched, QKeyEvent* ke)
	{
		const Qt::KeyboardModifiers mods = ke->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
		if (mods != Qt::ControlModifier || ke->isAutoRepeat()) { return false; }
		const int k = ke->key();
		if (k != Qt::Key_A && k != Qt::Key_C && k != Qt::Key_X && k != Qt::Key_V && k != Qt::Key_B) { return false; }

		auto* w = qobject_cast<QWidget*>(watched);
		if (!w || isTextInput(w)) { return false; }
		if (QWidget* fw = QApplication::focusWidget()) { if (isTextInput(fw)) { return false; } }

		Context c = contextFor(w);
		if (c.kind == Ctx::None) { c = contextFor(QApplication::widgetAt(QCursor::pos())); }
		if (c.kind == Ctx::None) { return false; }

		bool handled = false;
		if (k == Qt::Key_A)
		{
			// só no Piano Roll; no Song Editor o Ctrl+A original já funciona
			if (c.kind != Ctx::PianoRoll) { return false; }
			handled = pianoSelectAll(c);
		}
		else if (c.kind == Ctx::Song)
		{
			switch (k)
			{
			case Qt::Key_C: handled = songCopy(c, false); break;
			case Qt::Key_X: handled = songCopy(c, true); break;
			case Qt::Key_V: handled = songPaste(c); break;
			case Qt::Key_B: handled = songDuplicate(c); break;
			}
		}
		else if (c.kind == Ctx::PianoRoll && k == Qt::Key_B)
		{
			handled = pianoDuplicate(c);
		}
		if (handled) { ke->accept(); }
		return handled;
	}
};

// ----------------------------------------------------------- autoteste (debug)

void selfTest()
{
	QWidget* se = nullptr;
	for (QWidget* w : qApp->allWidgets())
	{
		if (std::strcmp(w->metaObject()->className(), "lmms::gui::SongEditor") == 0) { se = w; break; }
	}
	if (!se) { std::fprintf(stderr, "[flstyle-test] SongEditor não encontrado\n"); return; }
	auto key = [&](int k) {
		QKeyEvent ev(QEvent::KeyPress, k, Qt::ControlModifier);
		QApplication::sendEvent(se, &ev);
		QApplication::processEvents();
		QApplication::processEvents();
	};
	auto selectFirstTrack = [&]() {
		int n = 0;
		for (ClipView* cv : allClipViews(se))
		{
			bool on = trackIndexOf(cv->getClip()->getTrack()) == 0;
			static_cast<selectableObject*>(cv)->setSelected(on);
			n += on;
		}
		return n;
	};
	const int before = totalClips();
	const int s1 = selectFirstTrack();
	std::fprintf(stderr, "[flstyle-test] clipes antes: %d | selecionados (trilha 0): %d\n", before, s1);
	key(Qt::Key_B);
	std::fprintf(stderr, "[flstyle-test] após Ctrl+B: %d (esperado %d)\n", totalClips(), before + s1);
	const int afterB = totalClips();
	selectFirstTrack();
	key(Qt::Key_C);
	key(Qt::Key_V);
	std::fprintf(stderr, "[flstyle-test] após Ctrl+C, Ctrl+V: %d (esperado %d)\n", totalClips(), afterB + s1);
	const int afterV = totalClips();
	QApplication::processEvents();
	int sel = int(selectedClipViews(se).size());
	std::fprintf(stderr, "[flstyle-test] selecionados após colar: %d\n", sel);
	key(Qt::Key_X);
	QApplication::processEvents();
	std::fprintf(stderr, "[flstyle-test] após Ctrl+X: %d (esperado %d)\n", totalClips(), afterV - sel);
	// ---- Piano Roll: abre um clipe MIDI com notas, seleciona tudo e duplica
	MidiClip* target = nullptr; ClipView* targetView = nullptr;
	for (ClipView* cv : allClipViews(se))
	{
		Clip* c = cv->getClip();
		if (c->getTrack()->type() != Track::Type::Instrument) { continue; }
		auto* mc = static_cast<MidiClip*>(c);
		if (mc->notes().size() >= 3) { target = mc; targetView = cv; break; }
	}
	if (target)
	{
		QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(4, 4), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(targetView, &dbl);
		QApplication::processEvents();
		QWidget* pr = nullptr;
		for (QWidget* w : qApp->allWidgets())
		{
			if (std::strcmp(w->metaObject()->className(), "lmms::gui::PianoRoll") == 0) { pr = w; break; }
		}
		if (pr && static_cast<PianoRoll*>(pr)->currentMidiClip() == target)
		{
			const size_t n0 = target->notes().size();
			QKeyEvent a(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
			QApplication::sendEvent(pr, &a);
			size_t sel0 = 0; for (const Note* n : target->notes()) { sel0 += n->selected(); }
			QKeyEvent b(QEvent::KeyPress, Qt::Key_B, Qt::ControlModifier);
			QApplication::sendEvent(pr, &b);
			QApplication::processEvents();
			size_t sel1 = 0; for (const Note* n : target->notes()) { sel1 += n->selected(); }
			std::fprintf(stderr, "[flstyle-test] piano roll: notas %zu, selecionadas %zu -> após Ctrl+B: %zu (esperado %zu), selecionadas %zu\n",
				n0, sel0, target->notes().size(), n0 + sel0, sel1);
		}
		else { std::fprintf(stderr, "[flstyle-test] piano roll não abriu para o clipe de teste\n"); }
	}
	else { std::fprintf(stderr, "[flstyle-test] nenhum clipe MIDI com notas encontrado\n"); }
	std::fprintf(stderr, "[flstyle-test] FIM\n");
	if (!qEnvironmentVariableIsSet("LMMS_FLSTYLE_NOAUDIOTEST")) { flrackSelfTest(); fltransportSelfTest(); }
	if (!qEnvironmentVariableIsSet("LMMS_FLSTYLE_NOAUDIOTEST")) { flaudioSelfTest(); }
}

Filter* g_filter = nullptr;

__attribute__((constructor)) void flstyleInit()
{
	if (!QCoreApplication::instance()) { return; }
	const QByteArray id = mainExeBuildId();
	if (id != kExpectedBuildId && !qEnvironmentVariableIsSet("LMMS_FLSTYLE_FORCE"))
	{
		std::fprintf(stderr, "[flstyle] AVISO: este módulo foi feito para outro build do LMMS (%s); desativado.\n", id.constData());
		return;
	}
	g_filter = new Filter(QCoreApplication::instance());
	QCoreApplication::instance()->installEventFilter(g_filter);
	flrackInit();
	LOG("ativo (build-id %s)", id.constData());
	if (qEnvironmentVariableIsSet("LMMS_FLSTYLE_SELFTEST"))
	{
		QTimer::singleShot(qEnvironmentVariableIntValue("LMMS_FLSTYLE_SELFTEST") * 1000, QCoreApplication::instance(), []() { selfTest(); });
	}
}

} // namespace
