#include "RuntimeSolarSystemUi.h"

#include <algorithm>
#include <string>

#include "../third_party/imgui/imgui.h"
#include "../third_party/imgui/imgui_internal.h"
#include "VfxPreview.h"
#include "VfxSolarHost.h"
#include "RuntimeSolarSystemVerification.h"

namespace
{
	constexpr float kOrbitDegreesPerPixel = 0.25f;
	constexpr float kScrollZoomStep = 1.0f;

	// A layout saved on a larger screen would otherwise leave a panel mostly
	// off-screen (ImGui only keeps a few pixels visible). Pull it back into the
	// current viewport every frame in which it is out of bounds.
	void clampWindowToDisplay(const ImVec2& display)
	{
		const ImVec2 pos = ImGui::GetWindowPos();
		const ImVec2 size = ImGui::GetWindowSize();
		const float maxX = std::max(0.0f, display.x - size.x);
		const float maxY = std::max(0.0f, display.y - size.y);
		const float x = std::clamp(pos.x, 0.0f, maxX);
		const float y = std::clamp(pos.y, 0.0f, maxY);
		if (x != pos.x || y != pos.y)
		{
			ImGui::SetWindowPos(ImVec2(x, y), ImGuiCond_Always);
		}
	}

	void applyInput(const ImGuiIO& io, bool& edited)
	{
		using Solar = GL_RUNTIME::RuntimeSolarSystemVerification;
		const bool transientView = Solar::focusedBody() > Solar::planetCount();
		if (!io.WantCaptureMouse)
		{
			if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			{
				if (!transientView) edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::orbitBy(
					io.MouseDelta.x * kOrbitDegreesPerPixel,
					io.MouseDelta.y * kOrbitDegreesPerPixel
				);
			}
			if (io.MouseWheel != 0.0f)
			{
				if (!transientView) edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::zoomBy(
					io.MouseWheel * kScrollZoomStep
				);
			}
		}

		// Escape cancels a parameter drag or leaves an outcome preview even
		// while ImGui holds keyboard capture for the active widget
		// (WantCaptureKeyboard is true whenever any item is active, which is
		// exactly when a drag is in progress). A text field being edited keeps
		// its own Escape handling.
		const bool ejectionDraggingNow = GL_RUNTIME::RuntimeSolarSystemVerification::ejectionDragging();
		const bool ejectionPreviewNow = GL_RUNTIME::RuntimeSolarSystemVerification::ejectionPreviewActive();
		if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			if (ejectionDraggingNow)
			{
				// Cancel the drag: restore the previous values, record nothing.
				GL_RUNTIME::RuntimeSolarSystemVerification::ejectionEndDrag(false, nullptr);
				// ImGui keeps the slider active while the mouse button is still
				// held; without dropping the active id it would immediately
				// recompute the value from the pointer position and start a new
				// drag, undoing the cancellation. Clearing it lets the control
				// fall back to the restored committed value until the mouse is
				// released and pressed again.
				ImGui::ClearActiveID();
				return;
			}
			if (ejectionPreviewNow)
			{
				// Leave the outcome preview without touching the document.
				GL_RUNTIME::RuntimeSolarSystemVerification::ejectionClosePreview();
				return;
			}
		}

		// Ctrl+Z / Ctrl+Y (and Ctrl+Shift+Z) undo/redo the committed ejection
		// parameters. The generic editor shortcuts are skipped in solar mode, so
		// these never fight with the World command stack. They stay available
		// while a slider is active so an accidental drag commit can be undone
		// right away; ejectionUndo() cancels a drag in progress first.
		if (!io.WantTextInput && !io.KeyAlt && io.KeyCtrl)
		{
			if (ImGui::IsKeyPressed(ImGuiKey_Z, false))
			{
				const bool wasDragging = ejectionDraggingNow;
				const bool changed = io.KeyShift
					? GL_RUNTIME::RuntimeSolarSystemVerification::ejectionRedo(nullptr)
					: GL_RUNTIME::RuntimeSolarSystemVerification::ejectionUndo(nullptr);
				if (changed)
				{
					edited = true;
				}
				// Undo/redo cancel an in-progress drag; drop the active widget
				// too so the held slider cannot immediately restart the drag.
				if (wasDragging) ImGui::ClearActiveID();
			}
			if (ImGui::IsKeyPressed(ImGuiKey_Y, false))
			{
				const bool wasDragging = ejectionDraggingNow;
				if (GL_RUNTIME::RuntimeSolarSystemVerification::ejectionRedo(nullptr))
				{
					edited = true;
				}
				if (wasDragging) ImGui::ClearActiveID();
			}
		}

		if (io.WantCaptureKeyboard)
		{
			return;
		}

		// Body 0 is the sun; planets map to keys 1..N in table order. The count
		// comes from the scene so adding a body does not silently lose its key.
		static const ImGuiKey kNumberKeys[] = {
			ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4, ImGuiKey_5,
			ImGuiKey_6, ImGuiKey_7, ImGuiKey_8, ImGuiKey_9
		};
		constexpr int kNumberKeyCount =
			static_cast<int>(sizeof(kNumberKeys) / sizeof(kNumberKeys[0]));
		const int focusableBodies =
			GL_RUNTIME::RuntimeSolarSystemVerification::bodyCount() - 1;
		for (int index = 0; index < kNumberKeyCount && index < focusableBodies; ++index)
		{
			if (ImGui::IsKeyPressed(kNumberKeys[index], false))
			{
				if (index < Solar::planetCount()) edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::requestFocus(index + 1);
			}
		}
		if (ImGui::IsKeyPressed(ImGuiKey_0, false))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::requestFocus(0);
		}
		// Escape here means "back to the overview": drag cancel and preview
		// exit were already handled above.
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::requestOverview();
		}
	}

	void drawPanel(bool& edited)
	{
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		const float top = ImGui::GetFrameHeight() + 10.0f;
		const float available = std::max(120.0f, display.y - top - 10.0f);
		ImGui::SetNextWindowPos(ImVec2(10.0f, top), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(258.0f, std::min(available, 375.0f)), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Hierarchy##solar"))
		{
			clampWindowToDisplay(display);
			ImGui::TextColored(ImVec4(0.5f, 0.85f, 1.0f, 1.0f), "Solar System  /  Generator");
			const int planetCount = GL_RUNTIME::RuntimeSolarSystemVerification::planetCount();
			ImGui::TextUnformatted("Left drag: orbit   Wheel: zoom");
			ImGui::Text("1-%d: planets   0: sun", planetCount);
			ImGui::TextUnformatted("Esc: overview   same body: no move");
			ImGui::Separator();

			const int focused = GL_RUNTIME::RuntimeSolarSystemVerification::focusedBody();
			const int bodyCount = GL_RUNTIME::RuntimeSolarSystemVerification::bodyCount();
			for (int index = 0; index < bodyCount; ++index)
			{
				const std::string name = GL_RUNTIME::RuntimeSolarSystemVerification::bodyName(index);
				const bool selected = (focused == index);
				if (selected)
				{
					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
				}
				if (ImGui::Selectable(name.c_str(), selected))
				{
					if (index <= planetCount) edited = true;
					GL_RUNTIME::RuntimeSolarSystemVerification::requestFocus(index);
				}
				if (index > planetCount)
				{
					ImGui::SameLine();
					ImGui::TextDisabled("[%d]", index);
				}
				if (selected)
				{
					ImGui::PopStyleColor();
				}
			}

			ImGui::Separator();
			if (ImGui::Button("Overview"))
			{
				edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::requestOverview();
			}
			ImGui::SameLine();
			ImGui::Text("Distance: %.1f", GL_RUNTIME::RuntimeSolarSystemVerification::focusedDistance());
		}
		ImGui::End();

		const float width = std::min(335.0f, display.x * 0.42f);
		ImGui::SetNextWindowPos(ImVec2(display.x - width - 10.0f, top), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(width, std::min(available, 700.0f)), ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("Inspector##solar"))
		{
			ImGui::End();
			return;
		}
		clampWindowToDisplay(display);
		ImGui::TextColored(ImVec4(0.5f, 0.85f, 1.0f, 1.0f), "Solar generator");
		ImGui::Separator();
		ImGui::TextUnformatted("Camera transition");

		ImGui::SetNextItemWidth(130.0f);
		float secondsPerRatio =
			GL_RUNTIME::RuntimeSolarSystemVerification::transitionTravelSecondsPerRatio();
		if (ImGui::SliderFloat(
			"travel s/unit",
			&secondsPerRatio,
			0.0f,
			1.5f,
			"%.2f"
		))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setTransitionTravelSecondsPerRatio(
				secondsPerRatio
			);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Extra seconds per unit of target travel / framing distance");
		}

		ImGui::SetNextItemWidth(130.0f);
		float maxSeconds = GL_RUNTIME::RuntimeSolarSystemVerification::maxTransitionSeconds();
		if (ImGui::SliderFloat("max seconds", &maxSeconds, 1.0f, 6.0f, "%.2f"))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setMaxTransitionSeconds(maxSeconds);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Upper clamp of a focus flight");
		}

		ImGui::Separator();
		ImGui::TextUnformatted("Simulation");

		ImGui::SetNextItemWidth(130.0f);
		float timeScale = GL_RUNTIME::RuntimeSolarSystemVerification::simulationTimeScale();
		if (ImGui::SliderFloat("sim speed x", &timeScale, 0.05f, 5.0f, "%.2f"))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setSimulationTimeScale(timeScale);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Multiplies every orbital and spin rate");
		}

		ImGui::SetNextItemWidth(130.0f);
		float radiusScale = GL_RUNTIME::RuntimeSolarSystemVerification::orbitRadiusScale();
		if (ImGui::SliderFloat("orbit dist x", &radiusScale, 0.5f, 2.5f, "%.2f"))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setOrbitRadiusScale(radiusScale);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Multiplies every orbit radius (and the moon's)");
		}

		ImGui::SetNextItemWidth(130.0f);
		float spacing = GL_RUNTIME::RuntimeSolarSystemVerification::orbitSpacing();
		if (ImGui::SliderFloat("spacing x", &spacing, 0.6f, 1.6f, "%.2f"))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setOrbitSpacing(spacing);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Compresses/stretches the gaps between planets; Earth stays put");
		}
		ImGui::Separator();
		bool realScale = GL_RUNTIME::RuntimeSolarSystemVerification::realScale();
		if (ImGui::Checkbox("real scale", &realScale))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setRealScale(realScale);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip(
				"R = 40*aAU^0.75, r = 1.2*sqrt(rEarth); rebuilds the scene and "
				"keeps the simulation clock"
			);
		}
		ImGui::Separator();
		ImGui::TextUnformatted("Asteroid belt");

		bool belt = GL_RUNTIME::RuntimeSolarSystemVerification::beltEnabled();
		if (ImGui::Checkbox("belt", &belt))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setBeltEnabled(belt);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Rocks outside the outermost orbit; rebuilds the scene");
		}

		ImGui::SetNextItemWidth(130.0f);
		float beltDensity = GL_RUNTIME::RuntimeSolarSystemVerification::beltDensity();
		ImGui::SliderFloat("belt density x", &beltDensity, 0.05f, 5.0f, "%.2f");
		if (ImGui::IsItemDeactivatedAfterEdit())
		{
			// Rebuilding thousands of meshes every drag tick would lag the UI,
			// so the density is committed when the slider is released.
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setBeltDensity(beltDensity);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("1.0 is about 1200 rocks, 5.0 about 6000");
		}

		bool beltShadows = GL_RUNTIME::RuntimeSolarSystemVerification::beltCastShadows();
		if (ImGui::Checkbox("belt shadows", &beltShadows))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setBeltCastShadows(beltShadows);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Lets the rocks cast into the shadow atlas (three more draws per rock)");
		}

		ImGui::Text("asteroids: %d", GL_RUNTIME::RuntimeSolarSystemVerification::asteroidCount());

		ImGui::Separator();
		ImGui::TextUnformatted("Post process");

		ImGui::SetNextItemWidth(130.0f);
		float exposure = GL_RUNTIME::RuntimeSolarSystemVerification::exposure();
		if (ImGui::SliderFloat("exposure", &exposure, 0.1f, 4.0f, "%.2f"))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setExposure(exposure);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("HDR exposure before tone mapping");
		}

		int toneMode = GL_RUNTIME::RuntimeSolarSystemVerification::toneMappingMode();
		ImGui::SetNextItemWidth(130.0f);
		if (ImGui::Combo("tone mapping", &toneMode, "Exposure\0Reinhard\0"))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::setToneMappingMode(toneMode);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Exposure = plain clamp; Reinhard keeps highlight detail");
		}

		// ---- Random ejection source (docs/09 §B/§C) ---------------------
		ImGui::Separator();
		ImGui::TextUnformatted("VFX / Random ejection");

		using Solar = GL_RUNTIME::RuntimeSolarSystemVerification;
		const bool beltOn = Solar::beltEnabled();
		const bool ejectionDragging = Solar::ejectionDragging();
		const bool ejectionPreviewing = Solar::ejectionPreviewActive();
		const bool outcomePreview = ejectionPreviewing && !ejectionDragging;
		Solar::SolarEjectionValues ejection = Solar::ejectionValues();

		// A parameter gesture previews the draft while the control is held and
		// merges the whole gesture into ONE committed change on release. Esc
		// cancels the drag and restores the previous values.
		const auto finishEjectionGesture = [&edited]()
		{
			// Esc (or undo while dragging) already ended the drag and dropped
			// the active widget; nothing to commit or cancel here.
			if (!Solar::ejectionDragging())
			{
				return;
			}
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				if (Solar::ejectionEndDrag(true, nullptr))
				{
					edited = true;
				}
			}
			else if (ImGui::IsItemDeactivated())
			{
				if (Solar::ejectionDragging())
				{
					Solar::ejectionEndDrag(false, nullptr);
				}
			}
		};

		if (outcomePreview)
		{
			ImGui::BeginDisabled();
		}
		bool ejectionEnabled = ejection.enabled;
		if (ImGui::Checkbox("random ejection", &ejectionEnabled))
		{
			ejection.enabled = ejectionEnabled;
			if (Solar::ejectionCommit(ejection, true, nullptr))
			{
				edited = true;
			}
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Automatic ejection source: one in-flight rock with a ribbon trail (needs the asteroid belt)");
		}

		ImGui::SetNextItemWidth(130.0f);
		int seed = ejection.seed;
		if (ImGui::InputInt("seed", &seed, 1, 100))
		{
			seed = std::clamp(seed, 0, 2147483647);
			ejection.seed = seed;
			Solar::ejectionPreviewDraft(ejection, true, nullptr);
		}
		finishEjectionGesture();
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("PRNG seed of the ejection source (independent from beltSeed)");
		}

		ImGui::SetNextItemWidth(130.0f);
		int intervalTicks = ejection.intervalTicks;
		if (ImGui::SliderInt("interval ticks", &intervalTicks, 1080, 36000, "%d", ImGuiSliderFlags_Logarithmic))
		{
			ejection.intervalTicks = intervalTicks;
			Solar::ejectionPreviewDraft(ejection, true, nullptr);
		}
		finishEjectionGesture();
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Ticks between two scheduled ejections (60 ticks = 1 s); committing restarts the period");
		}

		ImGui::SetNextItemWidth(130.0f);
		float fallProbability = ejection.fallProbability;
		if (ImGui::SliderFloat("fall probability", &fallProbability, 0.0f, 1.0f, "%.2f"))
		{
			ejection.fallProbability = fallProbability;
			Solar::ejectionPreviewDraft(ejection, true, nullptr);
		}
		finishEjectionGesture();
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("1 = always falls into the Sun, 0 = always escapes");
		}

		ImGui::SetNextItemWidth(130.0f);
		float sizeRatio = ejection.sizeRatio;
		if (ImGui::SliderFloat("size ratio", &sizeRatio, 0.05f, 0.25f, "%.3f"))
		{
			ejection.sizeRatio = sizeRatio;
			Solar::ejectionPreviewDraft(ejection, true, nullptr);
		}
		finishEjectionGesture();
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Rock size as a fraction of the smallest belt rock");
		}

		ImGui::SetNextItemWidth(130.0f);
		float intensity = ejection.intensity;
		if (ImGui::SliderFloat("intensity", &intensity, 0.0f, 4.0f, "%.2f"))
		{
			ejection.intensity = intensity;
			Solar::ejectionPreviewDraft(ejection, false, nullptr);
		}
		finishEjectionGesture();
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Emission multiplier only; keeps the trajectory and the random stream");
		}

		if (ImGui::Button("Undo"))
		{
			if (Solar::ejectionUndo(nullptr))
			{
				edited = true;
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Redo"))
		{
			if (Solar::ejectionRedo(nullptr))
			{
				edited = true;
			}
		}
		ImGui::SameLine();
		ImGui::TextDisabled("Ctrl+Z / Ctrl+Y");
		if (outcomePreview)
		{
			ImGui::EndDisabled();
		}

		if (outcomePreview)
		{
			if (ImGui::Button("Exit preview"))
			{
				Solar::ejectionClosePreview();
			}
			ImGui::SameLine();
			ImGui::TextDisabled("Esc: exit preview");
		}
		else
		{
			if (!beltOn)
			{
				ImGui::BeginDisabled();
			}
			if (ImGui::Button("Preview impact"))
			{
				Solar::ejectionBeginOutcomePreview(0, nullptr);
			}
			ImGui::SameLine();
			if (ImGui::Button("Preview escape"))
			{
				Solar::ejectionBeginOutcomePreview(1, nullptr);
			}
			if (!beltOn)
			{
				ImGui::EndDisabled();
				ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Waiting for the asteroid belt to preview");
			}
		}

		// Live state line: drag hint, preview frame, or official host status.
		if (ejectionDragging)
		{
			ImGui::TextColored(ImVec4(0.8f, 0.85f, 1.0f, 1.0f), "Dragging: previewing draft; release commits, Esc cancels");
		}
		else if (outcomePreview)
		{
			const GL_RUNTIME::PreviewFrame frame = GL_RUNTIME::VfxPreview::instance().frame();
			ImGui::TextColored(
				ImVec4(0.8f, 0.85f, 1.0f, 1.0f),
				"Previewing %s ending: tick %lld",
				frame.outcome.empty() ? (Solar::ejectionPreviewMode() == 1 ? "escape" : "impact") : frame.outcome.c_str(),
				static_cast<long long>(frame.tick)
			);
			if (frame.hasSnapshot)
			{
				ImGui::Text(
					"emit %lld  effects %d",
					static_cast<long long>(frame.emitTick),
					frame.liveEffects
				);
				ImGui::Text("particles %d  samples %d", frame.liveParticles,
					frame.centerlineSamples
				);
			}
		}
		else if (!ejectionEnabled && !beltOn)
		{
			ImGui::TextDisabled("Ejection: disabled, asteroid belt is off");
		}
		else if (!beltOn)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Waiting: asteroid belt is off");
		}
		else if (!ejectionEnabled)
		{
			ImGui::TextDisabled("Ejection: disabled");
		}
		else
		{
			const GL_RUNTIME::SolarEjectionStatus status = GL_RUNTIME::VfxSolarHost::instance().status();
			if (status.active && !status.outcome.empty())
			{
				ImGui::TextWrapped(
					"flying: %s  tick %lld",
					status.outcome.c_str(),
					static_cast<long long>(status.currentTick)
				);
				ImGui::TextWrapped("emit %lld  live %d  particles %d",
					static_cast<long long>(status.emitTick),
					status.effectLive,
					status.liveParticles
				);
			}
			else if (status.hasNextEmit)
			{
				// Requirement 01: in the gap between flights show the
				// simulated seconds remaining until the next emission.
				const double remaining = std::max(0.0, GL_VFX::secondsFromTick(status.nextEmitTick - status.currentTick));
				ImGui::TextWrapped(
					"armed: next ejection in %.1f s  (tick %lld, emit tick %lld)",
					remaining,
					static_cast<long long>(status.currentTick),
					static_cast<long long>(status.nextEmitTick)
				);
			}
			else
			{
				ImGui::Text("armed: waiting for the next ejection (tick %lld)", static_cast<long long>(status.currentTick));
			}
		}
		const std::string ejectionStatus = Solar::ejectionStatus();
		if (!ejectionStatus.empty())
		{
			ImGui::TextWrapped("%s", ejectionStatus.c_str());
		}
		ImGui::End();
	}
}

namespace GL_RUNTIME
{
	bool RuntimeSolarSystemUi::draw()
	{
		if (!RuntimeSolarSystemVerification::isActive()) return false;
		bool edited = false;
		if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
			applyInput(ImGui::GetIO(), edited);
		drawPanel(edited);
		return edited;
	}
}
