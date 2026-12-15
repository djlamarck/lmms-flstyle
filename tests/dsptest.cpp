// SPDX-License-Identifier: GPL-2.0-or-later
#include "fldsp.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <random>
#include <regex>

using namespace fldsp;

static AudioData synthDrums(double bpm, double seconds, int sr, unsigned seed, double swing = 0.0, bool offbeatHats = true)
{
	std::mt19937 rng(seed);
	std::uniform_real_distribution<float> noise(-1.f, 1.f);
	std::normal_distribution<double> jitter(0.0, 0.003);
	AudioData a; a.sampleRate = sr; a.channels = 2;
	const size_t n = size_t(seconds * sr);
	a.samples.assign(n * 2, 0.f);
	const double beat = 60.0 / bpm;
	auto add = [&](double t, float* ph) {};
	(void)add;
	auto mix = [&](size_t i, float v) { a.samples[i * 2] += v; a.samples[i * 2 + 1] += v; };
	int beatIdx = 0;
	for (double t = 0; t < seconds; t += beat / 2.0, ++beatIdx)
	{
		const bool onBeat = beatIdx % 2 == 0;
		double tt = t + jitter(rng) + ((!onBeat) ? swing * beat / 2.0 : 0.0);
		const int beatNum = beatIdx / 2;
		size_t s0 = size_t(std::max(0.0, tt) * sr);
		if (onBeat && (beatNum % 4 == 0 || beatNum % 4 == 2)) // bumbo
		{
			for (size_t k = 0; k < size_t(0.18 * sr) && s0 + k < n; ++k)
			{
				const double x = double(k) / sr;
				mix(s0 + k, float(0.9 * std::sin(2 * M_PI * (50 * x + 60 * (1 - std::exp(-30 * x)) / 30 * 1.0)) * std::exp(-18 * x)));
			}
		}
		if (onBeat && (beatNum % 4 == 1 || beatNum % 4 == 3)) // caixa
		{
			for (size_t k = 0; k < size_t(0.15 * sr) && s0 + k < n; ++k)
			{
				const double x = double(k) / sr;
				mix(s0 + k, float(0.6 * noise(rng) * std::exp(-25 * x)));
			}
		}
		if (offbeatHats || onBeat) // chimbal
		{
			for (size_t k = 0; k < size_t(0.04 * sr) && s0 + k < n; ++k)
			{
				const double x = double(k) / sr;
				mix(s0 + k, float(0.25 * noise(rng) * std::exp(-90 * x)));
			}
		}
	}
	return a;
}

static double dominantFreq(const AudioData& a)
{
	// contagem de cruzamentos por zero no trecho central
	const size_t n = a.numFrames();
	const size_t i0 = n / 4, i1 = 3 * n / 4;
	size_t cross = 0;
	for (size_t i = i0 + 1; i < i1; ++i)
	{
		const float p = a.samples[(i - 1) * a.channels], q = a.samples[i * a.channels];
		if ((p < 0) != (q < 0)) { ++cross; }
	}
	return cross / 2.0 / (double(i1 - i0) / a.sampleRate);
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string dir = argc > 1 ? argv[1] : ".";
	int fails = 0;                  // erros do núcleo (stretch, pitch, ganho...): devem ser 0
	int realHit = 0, realTotal = 0; // detecção de BPM: taxa de acerto, não é 'falha'
	int synHit = 0, synTotal = 0;

	std::printf("== Amostras reais do LMMS (BPM no nome do arquivo) ==\n");
	std::regex re(R"(- ([0-9]+) BPM)");
	for (const char* sub : {"beats", "bassloops", "latin", "stringsnpads", "instruments", "misc", "drums"})
	{
		const std::string d = dir + "/" + sub;
		DIR* dp = opendir(d.c_str());
		if (!dp) { continue; }
		std::vector<std::string> names;
		while (auto* e = readdir(dp)) { names.push_back(e->d_name); }
		closedir(dp);
		std::sort(names.begin(), names.end());
		for (auto& nm : names)
		{
			std::smatch m;
			if (!std::regex_search(nm, m, re)) { continue; }
			const double expected = std::stod(m[1]);
			AudioData a;
			if (!readAudio(d + "/" + nm, a)) { continue; }
			const BpmResult r = detectBpm(a);
			const double err = std::fabs(r.bpm - expected);
			const bool ok = err <= 1.5;
			const bool oct = !ok && (std::fabs(r.bpm * 2 - expected) <= 3 || std::fabs(r.bpm / 2 - expected) <= 3);
			std::printf("%-4s %-34s esp %5.1f  det %7.2f (r %.3f g %.2f%s, %.1fs)%s\n", ok ? "OK" : (oct ? "OITV" : "ERRO"),
				nm.c_str(), expected, r.bpm, r.rhythmCv, r.gridScore, r.snappedToLength ? ", loop" : "", a.durationSec(),
				oct ? "  <- oitava" : "");
			++realTotal;
			if (ok) { ++realHit; }
		}
	}

	std::printf("\n== Sintéticos (16 s, sem alinhamento ao comprimento) ==\n");
	for (double bpm : {70.0, 85.0, 92.0, 100.0, 110.0, 120.0, 128.0, 135.0, 140.0, 150.0, 160.0, 174.0})
	{
		double worst = 0;
		for (unsigned seed : {1u, 2u, 3u})
		{
			AudioData a = synthDrums(bpm, 16.0 + seed * 0.37, 44100, seed, seed == 3 ? 0.12 : 0.0);
			const BpmResult r = detectBpm(a);
			worst = std::max(worst, std::fabs(r.bpm - bpm));
			if (seed == 1) { std::printf("  %6.1f -> %7.2f (conf %.2f)", bpm, r.bpm, r.confidence); }
		}
		const bool ok = worst <= 1.5;
		std::printf("   pior erro entre 3 variações: %.2f  %s\n", worst, ok ? "OK" : "ERRO");
		++synTotal;
		if (ok) { ++synHit; }
	}

	std::printf("\n== Sem ritmo (confiança deve ser baixa) ==\n");
	{
		AudioData k; k.sampleRate = 44100; k.channels = 2; k.samples.assign(44100 * 2 * 3, 0.f); // um único bumbo
		for (size_t i = 0; i < 8000; ++i) { float v = float(0.9 * std::sin(2 * M_PI * 55 * i / 44100.0) * std::exp(-12.0 * i / 44100.0)); k.samples[i * 2] = v; k.samples[i * 2 + 1] = v; }
		BpmResult r = detectBpm(k); std::printf("  bumbo único: bpm %.1f conf %.2f cv %.2f\n", r.bpm, r.confidence, r.rhythmCv);
		AudioData w; w.sampleRate = 44100; w.channels = 2; std::mt19937 g(5); std::uniform_real_distribution<float> u(-.3f, .3f);
		w.samples.resize(44100 * 2 * 10); for (auto& v : w.samples) { v = u(g); }
		r = detectBpm(w); std::printf("  ruído branco: bpm %.1f conf %.2f r %.3f\n", r.bpm, r.confidence, r.rhythmCv);
		AudioData p; p.sampleRate = 44100; p.channels = 2; p.samples.resize(44100 * 2 * 10);
		for (size_t i = 0; i < 44100 * 10; ++i) { float v = float(0.3 * std::sin(2 * M_PI * 220 * i / 44100.0) + 0.2 * std::sin(2 * M_PI * 330 * i / 44100.0)); p.samples[i * 2] = v; p.samples[i * 2 + 1] = v; }
		r = detectBpm(p); std::printf("  pad contínuo: bpm %.1f conf %.2f r %.3f g %.2f\n", r.bpm, r.confidence, r.rhythmCv, r.gridScore);
	}

	std::printf("\nDetecção de BPM (estimativa, dentro de ±1,5 BPM): amostras reais %d/%d, sintéticos %d/%d\n", realHit, realTotal, synHit, synTotal);
	if (getenv("FLDSP_ONLY_BPM")) { return 0; }
	std::printf("\n== Time-stretch ==\n");
	{
		AudioData src; readAudio(dir + "/beats/break02 - 141 BPM.ogg", src);
		for (double target : {120.0, 150.0, 100.0})
		{
			ProcessSettings s; s.timeRatio = 141.0 / target;
			AudioData out; std::atomic<int> prog{0};
			const bool ok = processAudio(src, s, out, &prog);
			const double expectedDur = src.durationSec() * s.timeRatio;
			const BpmResult r = detectBpm(out);
			const bool durOk = std::fabs(out.durationSec() - expectedDur) < 0.002;
			const bool bpmOk = std::fabs(r.bpm - target) <= 2.0;
			std::printf("  141 -> %5.0f: ok=%d duração %.3fs (esperado %.3fs) %s | BPM re-detectado %.2f %s\n", target, ok, out.durationSec(), expectedDur,
				durOk ? "OK" : "ERRO", r.bpm, bpmOk ? "OK" : "ERRO");
			if (!ok || !durOk || !bpmOk) { ++fails; }
		}
	}

	std::printf("\n== Pitch-shift (seno de 440 Hz, 2 s) ==\n");
	{
		AudioData sine; sine.sampleRate = 44100; sine.channels = 2; sine.samples.resize(44100 * 2 * 2);
		for (size_t i = 0; i < 88200; ++i) { float v = float(0.5 * std::sin(2 * M_PI * 440.0 * i / 44100.0)); sine.samples[i * 2] = v; sine.samples[i * 2 + 1] = v; }
		for (double st : {12.0, -12.0, 7.0, 0.5})
		{
			ProcessSettings s; s.semitones = st;
			AudioData out; const bool ok = processAudio(sine, s, out);
			const double want = 440.0 * std::pow(2.0, st / 12.0), got = dominantFreq(out);
			const bool fOk = std::fabs(got - want) / want < 0.01, dOk = out.numFrames() == sine.numFrames();
			std::printf("  %+5.1f st: freq %.1f Hz (esperado %.1f) %s | frames %zu->%zu %s\n", st, got, want, fOk ? "OK" : "ERRO", sine.numFrames(), out.numFrames(), dOk ? "OK" : "ERRO");
			if (!ok || !fOk || !dOk) { ++fails; }
		}
	}

	std::printf("\n== Ganho / normalizar / fades / reverso ==\n");
	{
		AudioData a; a.sampleRate = 44100; a.channels = 2; a.samples.assign(44100 * 2, 0.5f);
		a.samples[0] = 0.f; a.samples[1] = 0.f; // inicio mudo p/ detectar reverso
		ProcessSettings s; s.normalize = true; s.reverse = true; s.fadeInMs = 10; s.fadeOutMs = 10;
		AudioData out; processAudio(a, s, out);
		float pk = 0; for (float v : out.samples) { pk = std::max(pk, std::fabs(v)); }
		const bool pkOk = std::fabs(pk - std::pow(10.0, -1.0 / 20.0)) < 1e-3;
		const bool revOk = std::fabs(out.samples[(out.numFrames() - 1) * 2]) < 1e-6; // último frame (era o primeiro) = 0 (e fade-out)
		const bool fadeOk = std::fabs(out.samples[0]) < 1e-6;
		std::printf("  pico %.4f %s | reverso %s | fade-in zera o 1º frame %s\n", pk, pkOk ? "OK" : "ERRO", revOk ? "OK" : "ERRO", fadeOk ? "OK" : "ERRO");
		if (!pkOk || !revOk || !fadeOk) { ++fails; }
	}

	std::printf("\nFALHAS no núcleo (stretch/pitch/ganho/fades): %d\n", fails);
	return fails ? 1 : 0;
}
