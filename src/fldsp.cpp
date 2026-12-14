// SPDX-License-Identifier: GPL-2.0-or-later
#include "fldsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cstring>
#include <numeric>

#include <rubberband/RubberBandStretcher.h>
#include <sndfile.h>

namespace fldsp
{

// ------------------------------------------------------------------ E/S

bool readAudio(const std::string& path, AudioData& out, std::string* err)
{
	SF_INFO info;
	std::memset(&info, 0, sizeof(info));
	SNDFILE* f = sf_open(path.c_str(), SFM_READ, &info);
	if (!f)
	{
		if (err) { *err = sf_strerror(nullptr); }
		return false;
	}
	if (info.frames <= 0 || info.channels <= 0 || info.samplerate <= 0)
	{
		sf_close(f);
		if (err) { *err = "arquivo de áudio vazio"; }
		return false;
	}
	const int inCh = info.channels;
	std::vector<float> raw(size_t(info.frames) * inCh);
	const sf_count_t got = sf_readf_float(f, raw.data(), info.frames);
	sf_close(f);
	raw.resize(size_t(got) * inCh);

	out.sampleRate = info.samplerate;
	out.channels = std::min(inCh, 2); // o LMMS trabalha em estéreo
	out.samples.resize(size_t(got) * out.channels);
	for (sf_count_t i = 0; i < got; ++i)
	{
		for (int c = 0; c < out.channels; ++c) { out.samples[size_t(i) * out.channels + c] = raw[size_t(i) * inCh + c]; }
	}
	return true;
}

bool writeWavFloat(const std::string& path, const AudioData& in, std::string* err)
{
	SF_INFO info;
	std::memset(&info, 0, sizeof(info));
	info.samplerate = in.sampleRate;
	info.channels = in.channels;
	info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
	SNDFILE* f = sf_open(path.c_str(), SFM_WRITE, &info);
	if (!f)
	{
		if (err) { *err = sf_strerror(nullptr); }
		return false;
	}
	const sf_count_t n = sf_count_t(in.numFrames());
	const sf_count_t wrote = sf_writef_float(f, in.samples.data(), n);
	sf_close(f);
	if (wrote != n)
	{
		if (err) { *err = "falha ao gravar o arquivo"; }
		return false;
	}
	return true;
}

// ------------------------------------------------------------------ BPM

namespace
{

constexpr int kFftSize = 1024;

void fft(std::vector<std::complex<float>>& a)
{
	const size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; ++i)
	{
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1) { j ^= bit; }
		j ^= bit;
		if (i < j) { std::swap(a[i], a[j]); }
	}
	for (size_t len = 2; len <= n; len <<= 1)
	{
		const float ang = -2.0f * float(M_PI) / float(len);
		const std::complex<float> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < n; i += len)
		{
			std::complex<float> w(1.0f, 0.0f);
			for (size_t k = 0; k < len / 2; ++k)
			{
				const auto u = a[i + k];
				const auto v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}

double priorWeight(double bpm)
{
	// log-gaussiana em torno de 120 BPM (largura em oitavas)
	const double oct = std::log2(bpm / 120.0);
	return std::exp(-0.5 * (oct / 1.6) * (oct / 1.6));
}

} // namespace

BpmResult detectBpm(const AudioData& a)
{
	BpmResult res;
	res.durationSec = a.durationSec();
	const int sr = a.sampleRate;
	if (sr <= 0 || res.durationSec < 1.0) { return res; }

	// mono, no máximo 150 s
	const size_t n = std::min(a.numFrames(), size_t(150.0 * sr));
	std::vector<float> mono(n);
	float peak = 1e-9f;
	for (size_t i = 0; i < n; ++i)
	{
		float s = 0.f;
		for (int c = 0; c < a.channels; ++c) { s += a.samples[i * a.channels + c]; }
		mono[i] = s / float(a.channels);
		peak = std::max(peak, std::fabs(mono[i]));
	}
	if (peak < 1e-4f) { return res; }
	for (auto& v : mono) { v /= peak; }

	// envelope de início de notas: fluxo espectral em log
	// arquivos curtos (loops) usam passo fino para encaixar a grade com precisão
	const int hop = res.durationSec <= 20.0 ? std::max(32, int(std::lround(sr * 0.0015))) : std::max(128, int(std::lround(sr * 0.0058)));
	const double fps = double(sr) / hop;
	if (n < size_t(kFftSize) + size_t(hop) * 8) { return res; }
	const size_t nAll = (n - kFftSize) / hop + 1;

	std::vector<float> window(kFftSize);
	for (int i = 0; i < kFftSize; ++i) { window[i] = 0.5f - 0.5f * std::cos(2.0f * float(M_PI) * i / (kFftSize - 1)); }
	const int kLo = std::max(1, int(30.0 * kFftSize / sr));
	const int kHi = std::min(kFftSize / 2, int(12000.0 * kFftSize / sr));

	std::vector<std::complex<float>> buf(kFftSize);
	std::vector<float> prev(kFftSize / 2, 0.f);
	std::vector<float> fluxAll(nAll, 0.f);
	for (size_t t = 0; t < nAll; ++t)
	{
		const float* x = &mono[t * hop];
		for (int i = 0; i < kFftSize; ++i) { buf[i] = std::complex<float>(x[i] * window[i], 0.f); }
		fft(buf);
		float f = 0.f;
		for (int k = kLo; k < kHi; ++k)
		{
			const float L = std::log1p(std::abs(buf[k]));
			const float d = L - prev[k];
			if (d > 0.f) { f += d; }
			prev[k] = L;
		}
		fluxAll[t] = (t == 0) ? 0.f : f;
	}

	// janela de análise: até 60 s, começando no primeiro trecho com atividade
	double fMeanAll = std::accumulate(fluxAll.begin(), fluxAll.end(), 0.0) / double(nAll);
	size_t start = 0;
	while (start + 1 < nAll && fluxAll[start] < 1.5 * fMeanAll) { ++start; }
	start = start > size_t(fps * 0.1) ? start - size_t(fps * 0.1) : 0;
	const size_t nFrames = std::min(nAll - start, size_t(60.0 * fps));
	if (nFrames < size_t(fps * 1.0)) { return res; }
	std::vector<float> flux(fluxAll.begin() + start, fluxAll.begin() + start + nFrames);

	// há ritmo? (nível e variação do fluxo)
	double fMean = std::accumulate(flux.begin(), flux.end(), 0.0) / double(nFrames), fVar = 0.0;
	for (float v : flux) { fVar += (v - fMean) * (v - fMean); }
	const double fCv = std::sqrt(fVar / double(nFrames)) / (fMean + 1e-9);
	res.rhythmCv = fCv;
	if (fMean < 0.05 || fCv < 0.25) { return res; }

	// remove a média local e retifica
	std::vector<float> onset(nFrames);
	{
		const int W = std::max(3, int(0.5 * fps));
		std::vector<double> cs(nFrames + 1, 0.0);
		for (size_t i = 0; i < nFrames; ++i) { cs[i + 1] = cs[i] + flux[i]; }
		for (size_t i = 0; i < nFrames; ++i)
		{
			const size_t lo = i >= size_t(W) ? i - W : 0, hi = std::min(nFrames, i + W + 1);
			const double mean = (cs[hi] - cs[lo]) / double(hi - lo);
			onset[i] = std::max(0.f, float(flux[i] - mean));
		}
	}
	const double onsetMean = std::max(1e-9, std::accumulate(onset.begin(), onset.end(), 0.0) / double(nFrames));
	res.rhythmCv = onsetMean / (fMean + 1e-9); // força dos ataques em relação ao nível geral
	// precisa haver ao menos alguns ataques fortes e separados (senão não há andamento)
	{
		const float mx = *std::max_element(onset.begin(), onset.end());
		const int sep = std::max(2, int(0.08 * fps)), nbh = std::max(1, int(0.03 * fps));
		int peaks = 0;
		long last = -1000000;
		for (long i = 0; i < long(nFrames); ++i)
		{
			if (onset[size_t(i)] < 0.2f * mx || i - last < sep) { continue; }
			bool isMax = true;
			for (long d = std::max(0L, i - nbh); d <= std::min(long(nFrames) - 1, i + nbh) && isMax; ++d) { if (onset[size_t(d)] > onset[size_t(i)]) { isMax = false; } }
			if (isMax) { ++peaks; last = i; }
		}
		if (peaks < 4) { return res; }
	}

	// ---- pontuação por grade de pulsos: média do envelope nos pulsos / média geral
	const double kAlpha = 1.0;
	const double kSigma = 1.0;
	const double kPenalty = 0.4;
	const double kCenter = 120.0;
	auto pooled = [&](double x) { // máximo em ±1 quadro (tolera jitter)
		const long i = std::lround(x);
		double m = 0.0;
		for (long d = -1; d <= 1; ++d) { if (i + d >= 0 && i + d < long(nFrames)) { m = std::max(m, double(onset[size_t(i + d)])); } }
		return m;
	};
	struct Grid { double g = 0.0, cover = 0.0, score = 0.0; };
	auto gridScore = [&](double P, double bpm) { // P em quadros (fracionário)
		Grid best;
		const int phases = std::max(1, int(P));
		double bestSum = -1.0;
		int bestCnt = 1;
		for (int ph = 0; ph < phases; ++ph)
		{
			double sum = 0.0;
			int cnt = 0;
			for (double x = ph; x < double(nFrames) - 1; x += P) { sum += pooled(x); ++cnt; }
			if (cnt >= 3 && sum > bestSum) { bestSum = sum; bestCnt = cnt; }
		}
		if (bestSum < 0.0) { return best; }
		best.g = (bestSum / bestCnt) / onsetMean;
		best.cover = std::min(1.0, bestSum / (onsetMean * double(nFrames)));
		const double oct = std::log2(bpm / kCenter);
		best.score = best.g * std::pow(std::max(best.cover, 1e-6), kAlpha) * std::exp(-0.5 * (oct / kSigma) * (oct / kSigma));
		return best;
	};
	auto refine = [&](double bpm, double span, Grid* gOut) {
		const double p0 = 60.0 * fps / bpm;
		double bestP = p0;
		Grid bestG;
		bestG.score = -1.0;
		for (double P = p0 * (1.0 - span); P <= p0 * (1.0 + span); P += p0 * 0.0004)
		{
			const Grid gr = gridScore(P, 60.0 * fps / P);
			if (gr.score > bestG.score) { bestG = gr; bestP = P; }
		}
		*gOut = bestG;
		return 60.0 * fps / bestP;
	};

	// ---- candidatos
	struct Cand { double bpm; Grid gr; bool exact; };
	std::vector<Cand> cands;
	auto addCand = [&](double bpm, bool exact) {
		if (bpm < 70.0 || bpm >= 190.0) { return; }
		for (auto& c : cands) { if (std::fabs(c.bpm - bpm) / bpm < 0.01) { return; } }
		cands.push_back({bpm, Grid{}, exact});
	};

	// (1) picos da autocorrelação (quando há dados suficientes)
	{
		const double bpmMin = 50.0, bpmMax = 230.0;
		const int lmin = std::max(2, int(std::floor(fps * 60.0 / bpmMax)));
		const int lmax = int(std::ceil(fps * 60.0 / bpmMin));
		const int maxLag = std::min(int(nFrames) / 2, 9 * lmax);
		if (maxLag > 2 * lmin + 2)
		{
			std::vector<double> zm(onset.begin(), onset.end());
			for (auto& v : zm) { v -= onsetMean; }
			std::vector<double> ac(maxLag + 2, 0.0);
			for (int l = 0; l <= maxLag + 1 && size_t(l) < nFrames; ++l)
			{
				double s = 0.0;
				for (size_t t = 0; t + l < nFrames; ++t) { s += zm[t] * zm[t + l]; }
				ac[l] = s / double(nFrames - l);
			}
			if (ac[0] > 1e-12)
			{
				for (auto& v : ac) { v /= ac[0]; }
				auto at = [&](double lag) {
					if (lag < 0 || lag >= maxLag) { return 0.0; }
					const int i = int(lag);
					const double f = lag - i;
					return ac[i] * (1.0 - f) + ac[i + 1] * f;
				};
				auto comb = [&](double lag) {
					double sum = 0.0;
					int m = 0;
					for (int k = 1; k <= 8 && k * lag <= maxLag; ++k) { sum += at(k * lag); ++m; }
					return m < 2 ? at(lag) : sum / double(m);
				};
				std::vector<std::pair<double, double>> sc; // score, bpm
				for (double bpm = 55.0; bpm <= 215.0; bpm += 0.5) { sc.emplace_back(comb(60.0 * fps / bpm) * priorWeight(bpm), bpm); }
				std::vector<std::pair<double, double>> peaks;
				for (size_t i = 3; i + 3 < sc.size(); ++i)
				{
					bool isMax = true;
					for (int d = -3; d <= 3 && isMax; ++d) { if (d != 0 && sc[i + d].first > sc[i].first) { isMax = false; } }
					if (isMax && sc[i].first > 0.0) { peaks.push_back(sc[i]); }
				}
				std::sort(peaks.rbegin(), peaks.rend());
				for (size_t i = 0; i < peaks.size() && i < 4; ++i)
				{
					const double b = peaks[i].second;
					addCand(b, false);
					addCand(b * 2.0, false);
					addCand(b * 0.5, false);
				}
			}
		}
	}
	// (2) loops: andamentos que dão um número inteiro de compassos/tempos no comprimento
	const double D = res.durationSec;
	if (D >= 1.0 && D <= 60.0)
	{
		const int nbLo = std::max(2, int(std::ceil(D * 70.0 / 60.0))), nbHi = int(std::floor(D * 190.0 / 60.0));
		for (int step : {4, 2, 1})
		{
			bool any = false;
			for (int nb = nbLo; nb <= nbHi; ++nb)
			{
				if (nb % step != 0) { continue; }
				addCand(60.0 * nb / D, true);
				any = true;
			}
			if (any && step != 1) { break; }
			if (step == 1) { break; }
		}
	}
	if (cands.empty()) { return res; }

	const bool loopLike = D >= 1.0 && D <= 60.0;
	bool anyExact = false;
	for (auto& c : cands) { anyExact = anyExact || c.exact; }
	for (auto& c : cands)
	{
		if (c.exact) { c.gr = gridScore(60.0 * fps / c.bpm, c.bpm); }
		else { c.bpm = refine(c.bpm, 0.025, &c.gr); }
	}
	// candidatos "livres" que contradizem o comprimento do loop são penalizados
	if (loopLike && anyExact)
	{
		for (auto& c : cands)
		{
			if (c.exact) { continue; }
			bool near = false;
			for (auto& e : cands) { near = near || (e.exact && std::fabs(e.bpm - c.bpm) / c.bpm < 0.02); }
			if (!near) { c.gr.score *= kPenalty; }
		}
	}
	size_t bi = 0;
	for (size_t i = 1; i < cands.size(); ++i) { if (cands[i].gr.score > cands[bi].gr.score) { bi = i; } }

	// loops: a estimativa livre de arquivos curtos tem poucos pulsos e erra 1-3%; se houver um
	// andamento exato (número inteiro de compassos) dentro da tolerância, usa-o. A tolerância
	// encolhe com a duração, para não forçar arquivos longos (cuja estimativa já é precisa).
	if (loopLike && !cands[bi].exact)
	{
		const double tol = std::min(0.03, 0.04 / D);
		double bestRel = 1e9;
		size_t bj = bi;
		for (size_t j = 0; j < cands.size(); ++j)
		{
			if (!cands[j].exact) { continue; }
			const double rel = std::fabs(cands[j].bpm - cands[bi].bpm) / cands[bi].bpm;
			if (rel < tol && rel < bestRel) { bestRel = rel; bj = j; }
		}
		if (bj != bi) { cands[bi].bpm = cands[bj].bpm; cands[bi].exact = true; }
	}

	res.gridScore = cands[bi].gr.g;
	res.rawBpm = cands[bi].bpm;
	res.bpm = std::round(cands[bi].bpm * 100.0) / 100.0;
	res.snappedToLength = cands[bi].exact;
	res.confidence = std::clamp((cands[bi].gr.g - 1.2) / 2.0, 0.0, 1.0);
	return res;
}

// ------------------------------------------------------------------ processamento

bool processAudio(const AudioData& in, const ProcessSettings& s, AudioData& out,
	std::atomic<int>* progress, const std::atomic<bool>* cancel, std::string* err)
{
	auto setProgress = [&](int p) { if (progress) { progress->store(p); } };
	auto cancelled = [&]() { return cancel && cancel->load(); };

	const size_t ch = size_t(in.channels);
	size_t n = in.numFrames();
	if (n == 0 || ch == 0) { if (err) { *err = "áudio vazio"; } return false; }
	setProgress(1);

	// planar (+ reverso)
	std::vector<std::vector<float>> chan(ch, std::vector<float>(n));
	for (size_t i = 0; i < n; ++i)
	{
		const size_t src = s.reverse ? (n - 1 - i) : i;
		for (size_t c = 0; c < ch; ++c) { chan[c][i] = in.samples[src * ch + c]; }
	}

	const double pitchScale = std::pow(2.0, s.semitones / 12.0);
	const bool needRb = std::fabs(s.timeRatio - 1.0) > 1e-5 || std::fabs(s.semitones) > 1e-6;

	if (needRb)
	{
		using RB = RubberBand::RubberBandStretcher;
		const RB::Options opt = RB::OptionProcessOffline | RB::OptionEngineFiner;
		RB rb(size_t(in.sampleRate), ch, opt, s.timeRatio, pitchScale);
		rb.setExpectedInputDuration(n);
		const size_t blk = 4096;
		std::vector<const float*> ptrs(ch);

		for (size_t pos = 0; pos < n; pos += blk)
		{
			if (cancelled()) { if (err) { *err = "cancelado"; } return false; }
			const size_t m = std::min(blk, n - pos);
			for (size_t c = 0; c < ch; ++c) { ptrs[c] = &chan[c][pos]; }
			rb.study(ptrs.data(), m, pos + m >= n);
			setProgress(1 + int(40.0 * double(pos + m) / double(n)));
		}

		std::vector<std::vector<float>> res(ch);
		std::vector<std::vector<float>> tmp(ch);
		std::vector<float*> tptr(ch);
		auto drain = [&]() {
			int avail;
			while ((avail = rb.available()) > 0)
			{
				for (size_t c = 0; c < ch; ++c) { tmp[c].resize(size_t(avail)); tptr[c] = tmp[c].data(); }
				const size_t got = rb.retrieve(tptr.data(), size_t(avail));
				for (size_t c = 0; c < ch; ++c) { res[c].insert(res[c].end(), tmp[c].begin(), tmp[c].begin() + got); }
				if (got == 0) { break; }
			}
		};
		for (size_t pos = 0; pos < n; pos += blk)
		{
			if (cancelled()) { if (err) { *err = "cancelado"; } return false; }
			const size_t m = std::min(blk, n - pos);
			for (size_t c = 0; c < ch; ++c) { ptrs[c] = &chan[c][pos]; }
			rb.process(ptrs.data(), m, pos + m >= n);
			drain();
			setProgress(41 + int(55.0 * double(pos + m) / double(n)));
		}
		drain();

		const size_t want = size_t(std::max(1.0, std::llround(double(n) * s.timeRatio) * 1.0));
		for (size_t c = 0; c < ch; ++c) { res[c].resize(want, 0.f); }
		chan.swap(res);
		n = want;
	}

	// ganho, normalização
	float g = float(std::pow(10.0, s.gainDb / 20.0));
	if (s.normalize)
	{
		float pk = 1e-9f;
		for (size_t c = 0; c < ch; ++c) { for (float v : chan[c]) { pk = std::max(pk, std::fabs(v * g)); } }
		g *= float(std::pow(10.0, -1.0 / 20.0)) / pk;
	}
	// fades (lineares)
	const size_t fi = size_t(std::max(0.0, s.fadeInMs) * in.sampleRate / 1000.0);
	const size_t fo = size_t(std::max(0.0, s.fadeOutMs) * in.sampleRate / 1000.0);
	for (size_t c = 0; c < ch; ++c)
	{
		for (size_t i = 0; i < n; ++i)
		{
			float v = chan[c][i] * g;
			if (fi > 0 && i < fi) { v *= float(i) / float(fi); }
			if (fo > 0 && i + fo > n) { v *= float(n - i) / float(fo); }
			chan[c][i] = v;
		}
	}

	out.sampleRate = in.sampleRate;
	out.channels = in.channels;
	out.samples.resize(n * ch);
	for (size_t i = 0; i < n; ++i) { for (size_t c = 0; c < ch; ++c) { out.samples[i * ch + c] = chan[c][i]; } }
	setProgress(100);
	return true;
}

} // namespace fldsp
