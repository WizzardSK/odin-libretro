/*
 * Odin libretro core: a Gaelco board run a frame at a time, as the
 * desktop runs it (host/app/atvtrack_play.cpp, gaelco3d_play.cpp,
 * rollext_play.cpp), with the controls given as CabinetInputs and the
 * picture taken as the board's scene: the PowerVR boards' (ATV Track,
 * Smashing Drive, Gaelco Football), the Gaelco 3D's (Speed Up, Surf
 * Planet, Radikal Bikers, Football Power) and Rolling Extreme's.
 *
 * Odin is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 */

#ifndef ODIN_LIBRETRO_GAELCO_RUN_HPP
#define ODIN_LIBRETRO_GAELCO_RUN_HPP

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "odin/host/app/games.hpp"
#include "odin/machine/boards/atvtrack/atvtrack.hpp"
#include "odin/machine/boards/gaelco3d/gaelco3d_scene.hpp"
#include "odin/machine/boards/hikaru/hikaru_host.hpp"
#include "odin/machine/boards/rollext/d3plus_scene.hpp"
#include "odin/machine/chips/pmx1/pmx1_scene.hpp"

namespace odin {

/* What a Gaelco board drew: one of three kinds of scene */
struct GaelcoScene {
	enum class Kind { NONE, PMX, GAELCO3D, D3PLUS } kind = Kind::NONE;
	PmxScene pmx;
	Gaelco3dScene gaelco3d;
	std::shared_ptr<const D3plusScene> d3plus;
};

/* How the frame is to be drawn: the picture scale, the upscale mode
 * (DisplayUpscaleMode), whether the card sorts per pixel, the largest
 * texture it takes, and the pixels a wide picture adds on each side of a
 * screen of 640 (PictureHole::wide, 0 for none) */
struct GaelcoLook {
	unsigned scale = 1, flat_mode = 0;
	bool card_sorts = false, native = false;
	/* The Gaelco 3D's: both fields as the board keeps them, and the edges
	 * of a wide picture drawn (Display::board_fields, wide_edges) */
	bool board_fields = true, wide_edges = false;
	unsigned largest_texture = 0, wide = 0;
};

class GaelcoRun {
public:
	virtual ~GaelcoRun() = default;

	/* The board of a Gaelco game. `kept`: the file the board keeps its
	 * settings in (kept.bin of the game's saves), read now and written by
	 * power_off; `volume_frames`: Smashing Drive's volume set at power-on
	 * (VOLUME_UP_FRAMES of a START_VOLUMES), none for the others */
	static std::unique_ptr<GaelcoRun> make(const Game &game, const std::string &kept,
	                                       std::optional<unsigned> volume_frames);
	/* The machines of the game list it runs */
	static bool runs(const std::string &machine);

	/* The frames VOLUME + is held after VOLUME - for each of START_VOLUMES */
	static unsigned volume_up_frames(unsigned start_volume);

	/* One frame with these controls, drawn with that look */
	virtual void run_frame(const CabinetInputs &in, const GaelcoLook &look) = 0;
	/* The scene of the last frame, if it drew one */
	virtual GaelcoScene take_scene() = 0;
	virtual bool blanked() const { return false; }

	virtual unsigned frame() const = 0;
	/* Frames a second, and pairs of sound a second */
	virtual double fps() const = 0;
	virtual double sound_rate() const = 0;
	/* Left and right; the woofer's channel left in pairs (its lows) */
	virtual const std::vector<int16_t> &sound() const = 0;
	virtual const std::vector<int16_t> &woofer() const = 0;
	/* woofer() is a pair of speakers of its own, its woofer's lows mixed
	 * in (Speed Up's seat), not a woofer channel */
	virtual bool seat_sound() const { return false; }
	/* The lows of the woofer mixed into that seat: below `hz`, all of it
	 * at 0 (taken at the next frame, from any thread) */
	virtual void set_woofer_cutoff(double hz) { (void)hz; }
	/* The pixels of a screen of 640 its main view widens over (HACK, the
	 * game list's "widescreen"), 0 when it does not widen */
	virtual unsigned widens() const = 0;
	/* The outputs as JVS counts them, and how hard each drives (Board) */
	virtual std::span<const uint8_t> io_outputs() const = 0;
	virtual std::span<const uint8_t> output_levels() const = 0;
	/* The wheel motor's torque, as a drive board's (none without one) */
	virtual std::optional<int> drive_torque() const = 0;

	virtual bool save_state(const std::string &path) = 0;
	virtual bool load_state(const std::string &path) = 0;
	/* Its settings written to the kept file */
	virtual void power_off() = 0;
};

} /* namespace odin */

#endif
