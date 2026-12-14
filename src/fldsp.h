// SPDX-License-Identifier: GPL-2.0-or-later
// Núcleo de áudio do módulo flstyle: leitura/escrita, detecção de BPM e
// processamento (time-stretch, pitch-shift, ganho, fades, reverso).
// Não depende do LMMS nem do Qt.
#pragma once

#include <atomic>
#include <string>
#include <vector>

namespace fldsp
{

struct AudioData
{
	int sampleRate = 0;
	int channels = 0;
	std::vector<float> samples; // intercalado
	size_t numFrames() const { return channels > 0 ? samples.size() / size_t(channels) : 0; }
	double durationSec() const { return sampleRate > 0 ? double(numFrames()) / sampleRate : 0.0; }
};

bool readAudio(const std::string& path, AudioData& out, std::string* err = nullptr);
bool writeWavFloat(const std::string& path, const AudioData& in, std::string* err = nullptr);

struct BpmResult
{
	double bpm = 0.0;        // melhor estimativa (já ajustada ao comprimento do loop, se couber)
	double rawBpm = 0.0;     // estimativa antes do ajuste ao comprimento
	double confidence = 0.0; // 0..1
	bool snappedToLength = false;
	double durationSec = 0.0;
	double gridScore = 0.0;   // (diagnóstico) quanto das notas fortes cai na grade do andamento
	double rhythmCv = 0.0;    // (diagnóstico) variação do fluxo espectral
};

BpmResult detectBpm(const AudioData& a);

struct ProcessSettings
{
	double timeRatio = 1.0;  // duração_saída / duração_entrada (BPM_orig / BPM_alvo)
	double semitones = 0.0;  // transposição (inclui cents), mantém a duração
	double gainDb = 0.0;
	bool normalize = false;  // normaliza o pico para -1 dBFS (depois do ganho)
	bool reverse = false;
	double fadeInMs = 0.0;
	double fadeOutMs = 0.0;

	bool isNeutral() const
	{
		return timeRatio > 0.99999 && timeRatio < 1.00001 && semitones > -1e-6 && semitones < 1e-6
			&& gainDb > -1e-6 && gainDb < 1e-6 && !normalize && !reverse && fadeInMs <= 0 && fadeOutMs <= 0;
	}
};

// progress: 0..100 (opcional); cancel: se virar true, aborta e devolve false.
bool processAudio(const AudioData& in, const ProcessSettings& s, AudioData& out,
	std::atomic<int>* progress = nullptr, const std::atomic<bool>* cancel = nullptr, std::string* err = nullptr);

} // namespace fldsp
