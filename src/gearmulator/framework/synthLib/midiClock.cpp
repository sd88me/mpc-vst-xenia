#include "midiClock.h"

#include "midiTypes.h"

#include <cmath>

#include "plugin.h"

#include "dsp56kBase/logging.h"

#if 0
#define LOGMC(S)	LOG(S)
#else
#define LOGMC(S)	do{}while(false)
#endif

namespace synthLib
{
	static constexpr double ClockTicksPerQuarter = 24.0;

	void MidiClock::process(const float _bpm, const double _ppqPos, const bool _isPlaying, const size_t _sampleCount)
	{
		if(!_isPlaying || _bpm < 1.0f)
		{
			if(m_isPlaying)
				stop();
			return;
		}

		const double quartersPerSecond = _bpm / 60.0;
		const double clockTicksPerSecond = ClockTicksPerQuarter * quartersPerSecond;

		const double hostSamplerateInv = m_plugin.getHostSamplerateInv();

		const double clocksPerSample = clockTicksPerSecond * hostSamplerateInv;

		if(!m_isPlaying)
			start(_ppqPos);

		for(uint32_t i=0; i<static_cast<uint32_t>(_sampleCount); ++i)
		{
			if(m_clockTickPos >= 0.0)
			{
				m_clockTickPos -= 1.0;
				SMidiEvent evClock(MidiEventSource::Internal);
				evClock.a = M_TIMINGCLOCK;
				evClock.offset = i;
				m_plugin.insertMidiEvent(evClock);
			}
			m_clockTickPos += clocksPerSample;
		}
	}

	void MidiClock::restart()
	{
		if(m_isPlaying)
			stop();
	}

	void MidiClock::start(const double _ppqPos)
	{
		const double ticks = _ppqPos * ClockTicksPerQuarter;
		m_clockTickPos = ticks - std::ceil(ticks);

		m_isPlaying = true;

		LOGMC("Start at ppqPos=" << ppqPos << ", clock tick offset " << m_clockTickPos);

		SMidiEvent evClock(MidiEventSource::Internal);
		evClock.a = M_START;
		evClock.offset = 0;
		m_plugin.insertMidiEvent(evClock);
	}

	void MidiClock::stop()
	{
		m_isPlaying = false;

		SMidiEvent evStop(MidiEventSource::Internal);
		evStop.a = M_STOP;
		m_plugin.insertMidiEvent(evStop);
	}
}
