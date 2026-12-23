// Multithreaded render phase 1 — M2 T06 meteor presentation scenario.
//
// Collects the per-frame rows recorded by RuntimeSolarSystemVerification,
// writes out/time-meteor.csv, evaluates the eight T06 subchecks and reports
// the FrameCheck result. Pure CPU: no GL, no simulation advance.

#include "RuntimeFrameTimeScenario.h"

#include "VfxSolarHost.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace GL_RUNTIME
{
	namespace
	{
		constexpr double kPxEps = 0.5;
		constexpr double kPosEps = 1e-4;

		struct ScenarioState
		{
			bool active{ false };
			bool finished{ false };
			bool result{ false };
			std::string runId;
			std::string sampling{ "exact" };
			std::string outcome{ "impact" };
			bool planPrinted{ false };
			std::vector<FrameTimeScenarioFrame> frames;
		};

		ScenarioState state;

		double dist3(const double a[3], const double b[3])
		{
			const double dx = a[0] - b[0];
			const double dy = a[1] - b[1];
			const double dz = a[2] - b[2];
			return std::sqrt(dx * dx + dy * dy + dz * dz);
		}

		double dist2(const double a[2], const double b[2])
		{
			const double dx = a[0] - b[0];
			const double dy = a[1] - b[1];
			return std::sqrt(dx * dx + dy * dy);
		}

		bool finite2(const double a[2])
		{
			return std::isfinite(a[0]) && std::isfinite(a[1]);
		}

		bool finite3(const double a[3])
		{
			return std::isfinite(a[0]) && std::isfinite(a[1]) && std::isfinite(a[2]);
		}

		std::string hex64(std::uint64_t value)
		{
			std::ostringstream out;
			out << std::hex << std::setw(16) << std::setfill('0') << value;
			return out.str();
		}

		void reportSubcheck(const char* name, bool passed)
		{
			std::cout << "FrameSubcheck id=T06 sub=" << name << " passed=" << (passed ? "yes" : "no") << std::endl;
		}

		bool writeCsv(const std::vector<FrameTimeScenarioFrame>& frames, std::size_t* rowsWritten)
		{
			std::ofstream out("out/time-meteor.csv", std::ios::binary | std::ios::trunc);
			if (!out)
			{
				return false;
			}
			out << "runId,frameId,sampling,phase,view,focusIndex,tick,u,worldTime,planKey,anchorValid,"
				"anchorX,anchorY,anchorZ,bodyX,bodyY,bodyZ,targetX,targetY,targetZ,"
				"anchorPx,anchorPy,bodyPx,bodyPy,targetPx,targetPy,coreActive,centerlinePoints,"
				"eventCount,eventHash,listExitCount,reset\n";
			out << std::setprecision(9);
			std::size_t rows = 0;
			for (const auto& f : frames)
			{
				out << state.runId << ','
					<< f.frameId << ','
					<< state.sampling << ','
					<< f.phase << ','
					<< f.view << ','
					<< f.focusIndex << ','
					<< f.tick << ','
					<< f.u << ','
					<< f.worldTime << ','
					<< hex64(f.planKey) << ','
					<< (f.anchorValid ? 1 : 0) << ','
					<< f.anchor[0] << ',' << f.anchor[1] << ',' << f.anchor[2] << ','
					<< f.body[0] << ',' << f.body[1] << ',' << f.body[2] << ','
					<< f.target[0] << ',' << f.target[1] << ',' << f.target[2] << ','
					<< f.anchorPx[0] << ',' << f.anchorPx[1] << ','
					<< f.bodyPx[0] << ',' << f.bodyPx[1] << ','
					<< f.targetPx[0] << ',' << f.targetPx[1] << ','
					<< (f.coreActive ? 1 : 0) << ','
					<< f.centerlinePoints << ','
					<< f.eventCount << ','
					<< hex64(f.eventHash) << ','
					<< f.listExitCount << ','
					<< (f.reset ? 1 : 0) << '\n';
				++rows;
			}
			out.flush();
			if (!out)
			{
				return false;
			}
			*rowsWritten = rows;
			return true;
		}
	}

	void RuntimeFrameTimeScenario::begin(const FrameVerificationRequest& request)
	{
		state = ScenarioState{};
		state.active = true;
		state.runId = request.runId;
		state.sampling = request.sampling;
		state.outcome = request.frameTimeOutcome;
		VfxSolarHost::instance().setSmoothSampling(state.sampling == "smooth");
	}

	bool RuntimeFrameTimeScenario::active()
	{
		return state.active;
	}

	void RuntimeFrameTimeScenario::recordFrame(const FrameTimeScenarioFrame& frame)
	{
		if (!state.active)
		{
			return;
		}
		state.frames.push_back(frame);
		if (!state.planPrinted && frame.planKey != 0 && frame.durationTicks > 0)
		{
			state.planPrinted = true;
			std::ostringstream line;
			line << "FrameTimePlan emitTick=" << frame.emitTick
				<< " durationTicks=" << frame.durationTicks
				<< " retireTick=" << frame.retireTick
				<< " outcome=" << (frame.outcome == 1 ? "escape" : "impact")
				<< " planKey=" << hex64(frame.planKey);
			std::cout << line.str() << std::endl;
		}
		{
			std::ostringstream line;
			line << "FrameTimeSample frame=" << frame.frameId
				<< " sampling=" << state.sampling
				<< " phase=" << frame.phase
				<< " view=" << frame.view
				<< " tick=" << frame.tick
				<< " worldTime=" << std::setprecision(9) << frame.worldTime
				<< " u=" << std::setprecision(9) << frame.u
				<< " anchorValid=" << (frame.anchorValid ? 1 : 0)
				<< " eventHash=" << hex64(frame.eventHash);
			std::cout << line.str() << std::endl;
		}
	}

	bool RuntimeFrameTimeScenario::finish()
	{
		if (!state.active)
		{
			return true;
		}
		if (state.finished)
		{
			return state.result;
		}
		state.finished = true;
		VfxSolarHost::instance().setSmoothSampling(false);

		const auto& frames = state.frames;
		const bool wantEscape = state.outcome == "escape";

		// ---- clock / tick consistency (folded into anchor-body-target) ----
		bool clockOk = frames.size() == 2600;
		bool sawF5Reset = false;
		for (std::size_t i = 0; i < frames.size(); ++i)
		{
			const auto& f = frames[i];
			clockOk &= f.tick == static_cast<std::int64_t>(std::llround(f.worldTime * 60.0));
			clockOk &= f.worldTime >= 0.0;
			if (f.paused)
			{
				clockOk &= f.gameDt == 0.0;
			}
			else
			{
				clockOk &= f.gameDt > 0.0 && f.gameDt <= 0.25 + 1e-9;
				clockOk &= f.rawElapsedNs > 0 || i == 0;
			}
			if (f.frameId == 1)
			{
				clockOk &= f.reset;
			}
			else if (f.reset)
			{
				clockOk &= f.phase == "f5";
				sawF5Reset = true;
			}
			if (i > 0 && !f.paused)
			{
				const auto& prev = frames[i - 1];
				clockOk &= f.worldTime > prev.worldTime;
				const bool nearPreview = f.phase == "preview" || prev.phase == "preview";
				if (!nearPreview)
				{
					clockOk &= f.tick == prev.tick || f.tick == prev.tick + 1;
					clockOk &= std::fabs((f.worldTime - prev.worldTime) - (1.0 / 90.0)) < 1e-6;
				}
			}
		}
		clockOk &= sawF5Reset;

		// ---- anchor-body-target: anchor, body centre and camera target agree ----
		bool anchorOk = true;
		int anchorFrames = 0;
		int viewZeroAnchorFrames = 0;
		int viewOneAnchorFrames = 0;
		int viewZeroFrames = 0;
		int viewOneFrames = 0;
		for (const auto& f : frames)
		{
			if (f.view == 0)
			{
				++viewZeroFrames;
			}
			else if (f.view == 1)
			{
				++viewOneFrames;
			}
			if (f.phase == "preview" || !f.anchorValid)
			{
				continue;
			}
			++anchorFrames;
			if (f.view == 1)
			{
				++viewOneAnchorFrames;
			}
			else
			{
				++viewZeroAnchorFrames;
			}
			if (!f.projected || !finite2(f.anchorPx) || !finite2(f.bodyPx) || !finite2(f.targetPx)
				|| !finite3(f.anchor) || !finite3(f.body) || !finite3(f.target))
			{
				anchorOk = false;
				continue;
			}
			anchorOk &= std::fabs(f.anchorPx[0] - f.bodyPx[0]) <= kPxEps;
			anchorOk &= std::fabs(f.anchorPx[1] - f.bodyPx[1]) <= kPxEps;
			anchorOk &= std::fabs(f.anchorPx[0] - f.targetPx[0]) <= kPxEps;
			anchorOk &= std::fabs(f.anchorPx[1] - f.targetPx[1]) <= kPxEps;
			anchorOk &= dist3(f.anchor, f.body) <= kPosEps;
			anchorOk &= dist3(f.anchor, f.target) <= kPosEps;
		}
		anchorOk &= anchorFrames >= 100;
		anchorOk &= clockOk;

		// ---- end-trail: after endTick no anchor/core; tail only decays ----
		bool endOk = true;
		bool sawCenterline = false;
		std::uint64_t trailPlanKey = 0;
		int lastCenterline = -1;
		for (const auto& f : frames)
		{
			if (f.planKey == 0 || f.durationTicks <= 0)
			{
				continue;
			}
			if (f.planKey != trailPlanKey)
			{
				trailPlanKey = f.planKey;
				lastCenterline = -1;
				sawCenterline = false;
			}
			const std::int64_t endTick = f.emitTick + f.durationTicks;
			if (f.tick < endTick)
			{
				sawCenterline |= f.centerlinePoints > 0;
			}
			if (f.tick >= endTick)
			{
				endOk &= !f.anchorValid;
				endOk &= !f.coreActive;
				if (lastCenterline >= 0)
				{
					endOk &= f.centerlinePoints <= lastCenterline;
				}
			}
			lastCenterline = f.centerlinePoints;
		}
		endOk &= sawCenterline;

		// ---- list-exit-once: the meteor leaves the focus list exactly once ----
		int finalExitCount = frames.empty() ? 0 : frames.back().listExitCount;
		bool exitOk = finalExitCount == 1;

		// ---- focus-9: nine distinct focus targets, each settled at least once ----
		// Focus rows include the camera transition frames; only the settled
		// frames (body and camera target coincide) are required to agree.
		bool focusOk = true;
		bool seenFocus[9] = { false, false, false, false, false, false, false, false, false };
		bool settledFocus[9] = { false, false, false, false, false, false, false, false, false };
		int focusFrames = 0;
		for (const auto& f : frames)
		{
			if (f.phase != "focus")
			{
				continue;
			}
			++focusFrames;
			if (f.focusIndex < 0 || f.focusIndex > 8)
			{
				focusOk = false;
				continue;
			}
			if (f.view != 0)
			{
				focusOk = false;
			}
			seenFocus[f.focusIndex] = true;
			if (!f.projected || !finite2(f.bodyPx) || !finite2(f.targetPx) || !finite3(f.body) || !finite3(f.target))
			{
				continue;
			}
			if (std::fabs(f.bodyPx[0] - f.targetPx[0]) <= 0.6
				&& std::fabs(f.bodyPx[1] - f.targetPx[1]) <= 0.6
				&& dist3(f.body, f.target) <= 2e-4)
			{
				settledFocus[f.focusIndex] = true;
			}
		}
		for (int i = 0; i < 9; ++i)
		{
			focusOk &= seenFocus[i] && settledFocus[i];
		}
		focusOk &= focusFrames >= 9;

		// ---- two-views: both camera views are exercised; the follow view
		// carries the anchor frames (the free rig targets a focused body, not
		// the meteor anchor) ----
		bool viewsOk = viewZeroFrames >= 100 && viewOneFrames >= 20
			&& viewOneAnchorFrames >= 10 && anchorFrames >= 100;

		// ---- f5-reset: plan key changes, reset flag, meteor re-follows ----
		bool f5Ok = false;
		std::uint64_t planBeforeF5 = 0;
		bool havePlanBeforeF5 = false;
		for (const auto& f : frames)
		{
			if (f.phase == "follow" || f.phase == "end")
			{
				if (f.planKey != 0)
				{
					planBeforeF5 = f.planKey;
					havePlanBeforeF5 = true;
				}
			}
		}
		if (havePlanBeforeF5)
		{
			bool sawReset = false;
			bool sawNewPlan = false;
			bool sawRefollow = false;
			for (const auto& f : frames)
			{
				if (f.phase != "f5")
				{
					continue;
				}
				if (f.reset)
				{
					sawReset = true;
				}
				if (f.planKey != 0 && f.planKey != planBeforeF5)
				{
					sawNewPlan = true;
					if (f.meteorActive)
					{
						sawRefollow = true;
					}
				}
			}
			f5Ok = sawReset && sawNewPlan && sawRefollow;
		}

		// ---- preview-freeze: official tick/worldTime frozen, then resumes ----
		bool previewOk = false;
		{
			bool sawPreview = false;
			bool frozen = true;
			std::int64_t frozenTick = -1;
			double frozenWorld = -1.0;
			bool resumed = false;
			for (std::size_t i = 0; i < frames.size(); ++i)
			{
				const auto& f = frames[i];
				if (f.phase == "preview")
				{
					if (!sawPreview)
					{
						sawPreview = true;
						frozenTick = f.tick;
						frozenWorld = f.worldTime;
					}
					frozen &= f.tick == frozenTick && std::fabs(f.worldTime - frozenWorld) <= 1e-9;
					frozen &= f.paused;
				}
				else if (sawPreview && !resumed && f.phase == "idle")
				{
					resumed = f.worldTime > frozenWorld && f.tick > frozenTick;
				}
			}
			previewOk = sawPreview && frozen && resumed;
		}

		// ---- outcome: the live plan matches the requested ending ----
		bool outcomeOk = false;
		{
			bool sawPlan = false;
			bool match = true;
			for (const auto& f : frames)
			{
				if (f.planKey == 0 || f.durationTicks <= 0)
				{
					continue;
				}
				sawPlan = true;
				match &= f.outcome == (wantEscape ? 1 : 0);
			}
			outcomeOk = sawPlan && match;
		}

		const bool anchorBodyTarget = anchorOk;
		const bool endTrail = endOk;
		const bool listExitOnce = exitOk;
		const bool focus9 = focusOk;
		const bool twoViews = viewsOk;
		const bool f5Reset = f5Ok;
		const bool previewFreeze = previewOk;
		const bool outcome = outcomeOk;

		reportSubcheck("anchor-body-target", anchorBodyTarget);
		reportSubcheck("end-trail", endTrail);
		reportSubcheck("list-exit-once", listExitOnce);
		reportSubcheck("focus-9", focus9);
		reportSubcheck("two-views", twoViews);
		reportSubcheck("f5-reset", f5Reset);
		reportSubcheck("preview-freeze", previewFreeze);
		reportSubcheck("outcome", outcome);

		std::size_t rows = 0;
		const bool csvOk = writeCsv(frames, &rows);
		const bool passed = anchorBodyTarget && endTrail && listExitOnce && focus9 && twoViews
			&& f5Reset && previewFreeze && outcome && csvOk && rows == frames.size();

		std::cout << "FrameTimeExport path=out/time-meteor.csv ok=" << (csvOk ? "yes" : "no")
			<< " rows=" << rows << std::endl;
		std::cout << "FrameCheck id=T06 case=time/meteor execution=single passed="
			<< (passed ? "yes" : "no") << std::endl;
		RuntimeFramePipelineVerification::reportTimeCaseResult(passed);
		state.result = passed;
		return passed;
	}
}
