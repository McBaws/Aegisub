// Copyright (c) 2026, Aegisub contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
// Aegisub Project http://www.aegisub.org/

#ifdef WITH_DIRECTSOUND
#include "audio_player_dsound_format.h"

#include <libaegisub/audio/provider.h>
#include <libaegisub/log.h>

#include <cstdint>

#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

WAVEFORMATEXTENSIBLE GetDirectSoundFormat(agi::AudioProvider const& provider) {
	WAVEFORMATEXTENSIBLE format = {};
	auto& wave = format.Format;
	wave.wFormatTag = WAVE_FORMAT_PCM;
	wave.nSamplesPerSec = provider.GetSampleRate();
	wave.nChannels = provider.GetChannels();
	wave.wBitsPerSample = provider.GetBytesPerSample() * 8;
	wave.nBlockAlign = wave.nChannels * wave.wBitsPerSample / 8;
	wave.nAvgBytesPerSec = wave.nSamplesPerSec * wave.nBlockAlign;

	// DirectSound rejects more than two channels without a speaker mask
	if (wave.nChannels > 2) {
		wave.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
		wave.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
		format.Samples.wValidBitsPerSample = wave.wBitsPerSample;
		format.dwChannelMask = provider.GetChannelLayout();
		format.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
	}

	return format;
}

/// Get the speaker mask of the default output device, or 0 if it can't be determined
uint32_t GetDirectSoundSpeakerLayout() {
	using Microsoft::WRL::ComPtr;

	// COM has already been initialized on the main thread by wx
	ComPtr<IMMDeviceEnumerator> enumerator;
	ComPtr<IMMDevice> device;
	ComPtr<IAudioClient> client;
	WAVEFORMATEX *format = nullptr;
	if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
		FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
		FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) ||
		FAILED(client->GetMixFormat(&format)))
	{
		LOG_D("audio/player/dsound") << "Could not get the format of the default output device";
		return 0;
	}

	uint32_t layout = 0;
	if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
		layout = reinterpret_cast<WAVEFORMATEXTENSIBLE *>(format)->dwChannelMask;
	CoTaskMemFree(format);

	LOG_D("audio/player/dsound") << "Speaker mask of the default output device: " << layout;
	return layout;
}
#endif
