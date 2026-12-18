#include "RuntimeSolarSystemUi.h"

#include <algorithm>
#include <string>

#include "../third_party/imgui/imgui.h"
#include "RuntimeSolarSystemVerification.h"

namespace
{
	constexpr float kOrbitDegreesPerPixel = 0.25f;
	constexpr float kScrollZoomStep = 1.0f;

	void applyInput(const ImGuiIO& io, bool& edited)
	{
		if (!io.WantCaptureMouse)
		{
			if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			{
				edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::orbitBy(
					io.MouseDelta.x * kOrbitDegreesPerPixel,
					io.MouseDelta.y * kOrbitDegreesPerPixel
				);
			}
			if (io.MouseWheel != 0.0f)
			{
				edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::zoomBy(
					io.MouseWheel * kScrollZoomStep
				);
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
				edited = true;
				GL_RUNTIME::RuntimeSolarSystemVerification::requestFocus(index + 1);
			}
		}
		if (ImGui::IsKeyPressed(ImGuiKey_0, false))
		{
			edited = true;
			GL_RUNTIME::RuntimeSolarSystemVerification::requestFocus(0);
		}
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
		ImGui::SetNextWindowSize(ImVec2(258.0f, std::min(available, 345.0f)), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Hierarchy##solar"))
		{
			ImGui::TextColored(ImVec4(0.5f, 0.85f, 1.0f, 1.0f), "Solar System  /  Generator");
			const int planetCount = GL_RUNTIME::RuntimeSolarSystemVerification::bodyCount() - 1;
			ImGui::TextUnformatted("Left drag: orbit   Wheel: zoom");
			ImGui::Text("1-%d: focus planet   0: sun", planetCount);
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
					edited = true;
					GL_RUNTIME::RuntimeSolarSystemVerification::requestFocus(index);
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
		ImGui::SetNextWindowSize(ImVec2(width, std::min(available, 465.0f)), ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("Inspector##solar"))
		{
			ImGui::End();
			return;
		}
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





