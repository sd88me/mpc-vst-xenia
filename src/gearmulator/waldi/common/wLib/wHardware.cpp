#include "wHardware.h"

#include "dsp56kEmu/audio.h"

#include "synthLib/midiBufferParser.h"

#include "hardwareLib/sciMidi.h"

#include "mc68k/mc68k.h"

namespace wLib
{
	constexpr uint32_t g_syncEsaiFrameRate = 8;
	constexpr uint32_t g_syncHaltDspEsaiThreshold = 16;

	static_assert((g_syncEsaiFrameRate & (g_syncEsaiFrameRate - 1)) == 0, "esai frame sync rate must be power of two");
	static_assert(g_syncHaltDspEsaiThreshold >= g_syncEsaiFrameRate * 2, "esai DSP halt threshold must be greater than two times the sync rate");

	Hardware::Hardware(const double& _samplerate) : m_samplerateInv(1.0 / _samplerate)
	{
	}

	void Hardware::haltDSP()
	{
		if(m_haltDSP)
			return;

		std::lock_guard uLockHalt(m_haltDSPmutex);
		m_haltDSP = true;
	}

	void Hardware::resumeDSP()
	{
		if(!m_haltDSP)
			return;

		{
			std::lock_guard uLockHalt(m_haltDSPmutex);
			m_haltDSP = false;
		}
		m_haltDSPcv.notify_one();
	}

	void Hardware::ucYieldLoop(const std::function<bool()>& _continue)
	{
		const bool dspHalted = m_haltDSP;

		resumeDSP();

		if(!m_terminateUcThread && _continue())
		{
			// Let the DSP advance even when it is already ahead of the cycles granted to the UC.
			setUcWaitsForDsp(true);
			// Keep the original boot handshake cadence until the first audio frame.
			while(m_esaiFrameIndex == 0 && !m_terminateUcThread && _continue())
				std::this_thread::yield();
			std::unique_lock lock(m_ucDspMutex);
			m_ucDspChanged.wait(lock, [&]{ return m_terminateUcThread || !_continue(); });
			lock.unlock();
			setUcWaitsForDsp(false);
		}

		if(dspHalted && !m_terminateUcThread)
			haltDSP();
	}

	void Hardware::notifyUcDspProgress()
	{
		// Pair a DSP state change with the UC's predicate check and sleep.
		{
			std::lock_guard lock(m_ucDspMutex);
		}
		m_ucDspChanged.notify_one();
	}

	void Hardware::requestUcTermination()
	{
		{
			std::lock_guard lock(m_ucDspMutex);
			m_terminateUcThread = true;
		}
		m_ucDspChanged.notify_one();
		{
			std::lock_guard lock(m_haltDSPmutex);
			m_ucGranting = false;
			m_haltDSP = false;
		}
		m_haltDSPcv.notify_all();
		{
			std::lock_guard lock(m_esaiFrameAddedMutex);
		}
		m_esaiFrameAddedCv.notify_one();
	}

	void Hardware::ucThreadTerminated()
	{
		{
			std::lock_guard lock(m_haltDSPmutex);
			m_haltDSP = false;
			m_ucGranting = false;
		}
		m_haltDSPcv.notify_all();
	}

	void Hardware::grantFrame(const uint32_t _frame)
	{
		m_ucGrantedFrame = _frame;

		// the first grant turns the limit on, under the mutex so that it cannot undo requestUcTermination
		if(!m_ucGranting)
		{
			std::lock_guard lock(m_haltDSPmutex);
			m_ucGranting = !m_terminateUcThread;
		}

		wakeDspIfWaiting();
	}

	void Hardware::setUcWaitsForDsp(const bool _wait)
	{
		m_ucWaitsForDsp = _wait;
		if(_wait)
			wakeDspIfWaiting();
	}

	void Hardware::wakeDspIfWaiting()
	{
		// The DSP sets m_dspWaitsForUc before its last check, the UC stores what it changed before it reads the flag:
		// one of the two sees the other, so the UC takes the mutex only when the DSP waits. Taking it keeps the notify
		// from falling between the DSP's check and its wait. A DSP that the UC halts waits for resumeDSP instead
		if(!m_dspWaitsForUc || m_haltDSP)
			return;
		{
			std::lock_guard lock(m_haltDSPmutex);
		}
		m_haltDSPcv.notify_one();
	}

	bool Hardware::dspHeldByGrant() const
	{
		return m_ucGranting && !m_ucWaitsForDsp && m_esaiFrameIndex - m_ucGrantedFrame > g_syncHaltDspEsaiThreshold;
	}

	bool Hardware::dspMayRun() const
	{
		return !m_haltDSP && !dspHeldByGrant();
	}

	void Hardware::sendMidi(const synthLib::SMidiEvent& _ev)
	{
		m_midiIn.push_back(_ev);
	}

	void Hardware::receiveMidi(std::vector<uint8_t>& _data)
	{
		getMidi().read(_data);
	}

	void Hardware::onEsaiCallback(dsp56k::Audio& _audio)
	{
		++m_esaiFrameIndex;

		processMidiInput();

		if((m_esaiFrameIndex & (g_syncEsaiFrameRate-1)) == 0)
			m_esaiFrameAddedCv.notify_one();

		m_requestedFramesAvailableMutex.lock();

		if(m_requestedFrames && _audio.getAudioOutputs().size() >= m_requestedFrames)
		{
			m_requestedFramesAvailableMutex.unlock();
			m_requestedFramesAvailableCv.notify_one();
		}
		else
		{
			m_requestedFramesAvailableMutex.unlock();
		}

		std::unique_lock uLock(m_haltDSPmutex);

		if(dspMayRun())
			return;

		// the UC may wait for a frame while the DSP is about to wait for the UC: wake it, under its mutex so that the
		// wakeup cannot fall between its check and its wait
		uLock.unlock();
		{
			std::lock_guard lock(m_esaiFrameAddedMutex);
		}
		m_esaiFrameAddedCv.notify_one();
		uLock.lock();

		// set before the check in wait(), see wakeDspIfWaiting
		m_dspWaitsForUc = true;
		m_haltDSPcv.wait(uLock, [&]{ return dspMayRun(); });
		m_dspWaitsForUc = false;
	}

	void Hardware::syncUcToDSP()
	{
		if(m_remainingUcCycles > 0)
			return;

		// we can only use ESAI to clock the uc once it has been enabled
		if(m_esaiFrameIndex <= 0)
			return;

		if(m_esaiFrameIndex == m_lastEsaiFrameIndex)
		{
			resumeDSP();
			std::unique_lock uLock(m_esaiFrameAddedMutex);
			m_esaiFrameAddedCv.wait(uLock, [this]{return m_terminateUcThread || m_esaiFrameIndex != m_lastEsaiFrameIndex;});
			if(m_terminateUcThread)
				return;
		}

		const uint32_t esaiFrameIndex = m_esaiFrameIndex;

		const auto ucClock = getUc().getSim().getSystemClockHz();

		const double ucCyclesPerFrame = static_cast<double>(ucClock) * m_samplerateInv;

		const auto esaiDelta = esaiFrameIndex - m_lastEsaiFrameIndex;

		// if the UC consumed more cycles than it was allowed to, remove them from remaining cycles
		m_remainingUcCyclesD += static_cast<double>(m_remainingUcCycles);

		// add cycles for the ESAI time that has passed
		m_remainingUcCyclesD += ucCyclesPerFrame * static_cast<double>(esaiDelta);

		// set new remaining cycle count
		m_remainingUcCycles = static_cast<int64_t>(m_remainingUcCyclesD);

		// and consume them
		m_remainingUcCyclesD -= static_cast<double>(m_remainingUcCycles);

		if(esaiDelta > g_syncHaltDspEsaiThreshold)
		{
			haltDSP();
		}
		else
		{
			resumeDSP();
		}

		m_lastEsaiFrameIndex = esaiFrameIndex;

		grantFrame(esaiFrameIndex);
	}

	void Hardware::processMidiInput()
	{
		++m_midiOffsetCounter;

		while(!m_midiIn.empty())
		{
			const auto& e = m_midiIn.front();

			if(e.offset > m_midiOffsetCounter)
				break;

			getMidi().write(e);
			m_midiIn.pop_front();
		}
	}
}
